from collections import Counter
from pathlib import Path
import random
import subprocess
import sys
import tempfile

launcher, count_flag, worker = sys.argv[1:]
rng = random.Random(4412)
datasets = [(3, b""), (5, b"\xe2"), (3, rng.randbytes(917_511)), (3, rng.randbytes(5_242_897))]
with tempfile.TemporaryDirectory(prefix="paraseal-mpi-") as tmp:
    source = Path(tmp) / "counts.bin"
    for ranks, data in datasets:
        source.write_bytes(data)
        result = subprocess.run([launcher, count_flag, str(ranks), worker, str(source)],
                                capture_output=True, text=True, timeout=25, check=True)
        lines = dict(line.split(",") for line in result.stdout.splitlines())
        assert lines.pop("ranks") == str(ranks)
        assert int(lines.pop("bytes")) == len(data)
        expected = Counter(data)
        assert len(lines) == 256
        assert all(int(lines[str(i)]) == expected[i] for i in range(256))
    result = subprocess.run([launcher, count_flag, "3", worker, str(source.parent / "missing.bin")],
                            capture_output=True, text=True, timeout=25)
    assert result.returncode != 0
print("MPI histograms matched sequential results for empty, short, uneven, and multi-round inputs; a missing file failed cleanly.")
