param(
    [string]$Compiler,
    [switch]$Publish,
    [string]$PublishDirectory = 'build/desktop',
    [switch]$WithMpi
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$toolRoot = if ($env:PARASEAL_BUILD_TOOLS) { $env:PARASEAL_BUILD_TOOLS } else { Join-Path $root '.tools' }
$localCmake = Join-Path $toolRoot 'cmake/data/bin/cmake.exe'
$localNinja = Join-Path $toolRoot 'bin/ninja.exe'
$cmake = if (Test-Path $localCmake) { $localCmake } else { (Get-Command cmake -ErrorAction Stop).Source }
$ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
if (-not $Compiler) { $Compiler = (Get-Command gcc -ErrorAction Stop).Source }

Push-Location $root
try {
    $parameters = @('--preset', 'windows-cpu', "-DCMAKE_C_COMPILER=$Compiler")
    if (Test-Path $localNinja) { $parameters += "-DCMAKE_MAKE_PROGRAM=$localNinja" }
    $ucrtRoot = Split-Path (Split-Path $Compiler) -Parent
    $parameters += "-DCMAKE_PREFIX_PATH=$ucrtRoot"
    if (Test-Path (Join-Path $ucrtRoot 'lib/libz.a')) {
        $parameters += "-DZLIB_LIBRARY=$ucrtRoot/lib/libz.a"
    }
    if (-not $env:OPENSSL_ROOT_DIR -and (Test-Path (Join-Path $ucrtRoot 'lib/libcrypto.a'))) {
        $parameters += "-DOPENSSL_ROOT_DIR=$ucrtRoot"
    }
    $mpi = if ($WithMpi) { 'ON' } else { 'OFF' }
    $parameters += "-DPARASEAL_ENABLE_MPI=$mpi"
    & $cmake @parameters
    if ($LASTEXITCODE) { throw "CMake configuration failed ($LASTEXITCODE)." }
    & $cmake --build --preset windows-cpu
    if ($LASTEXITCODE) { throw "Native build failed ($LASTEXITCODE)." }
    & $ctest --preset windows-cpu
    if ($LASTEXITCODE) { throw "Native tests failed ($LASTEXITCODE)." }
    if ($Publish) {
        dotnet publish frontend/ParaSeal.Desktop -c Release -r win-x64 --self-contained -o $PublishDirectory
    } else {
        dotnet build ParaSeal.sln -c Release
    }
    if ($LASTEXITCODE) { throw "Desktop build failed ($LASTEXITCODE)." }
} finally {
    Pop-Location
}
