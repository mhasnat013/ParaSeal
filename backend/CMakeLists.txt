if(NOT WIN32)
    message(FATAL_ERROR "The initial filesystem provider requires Windows.")
endif()

find_package(OpenMP REQUIRED COMPONENTS C)
find_package(ZLIB REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBARCHIVE REQUIRED libarchive)
set(OPENSSL_USE_STATIC_LIBS TRUE)
find_package(OpenSSL 3.2 REQUIRED COMPONENTS Crypto)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/compression/techniques/delta_cuda.ptx" CUDA_DELTA_ESCAPED)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/compression/techniques/delta_cuda.ptx)
string(REPLACE "\n" "\\n\"\n\"" CUDA_DELTA_ESCAPED "${CUDA_DELTA_ESCAPED}")
configure_file(src/compression/techniques/cuda_delta_image.h.in cuda_delta_image.h @ONLY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/compression/techniques/rle_cuda.ptx" CUDA_RLE_ESCAPED)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/compression/techniques/rle_cuda.ptx)
string(SUBSTRING "${CUDA_RLE_ESCAPED}" 0 3000 CUDA_RLE_PART1)
string(SUBSTRING "${CUDA_RLE_ESCAPED}" 3000 -1 CUDA_RLE_PART2)
string(REPLACE "\n" "\\n\"\n\"" CUDA_RLE_PART1 "${CUDA_RLE_PART1}")
string(REPLACE "\n" "\\n\"\n\"" CUDA_RLE_PART2 "${CUDA_RLE_PART2}")
configure_file(src/compression/techniques/rle_cuda_image.h.in cuda_rle_image.h @ONLY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/compression/techniques/deflate_cuda.ptx" CUDA_DEFLATE_IMAGE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/compression/techniques/deflate_cuda.ptx)
string(LENGTH "${CUDA_DEFLATE_IMAGE}" CUDA_DEFLATE_LENGTH)
set(CUDA_DEFLATE_PARTS "static const char *const ps_deflate_image[] = {\n")
set(CUDA_DEFLATE_OFFSET 0)
while(CUDA_DEFLATE_OFFSET LESS CUDA_DEFLATE_LENGTH)
    string(SUBSTRING "${CUDA_DEFLATE_IMAGE}" ${CUDA_DEFLATE_OFFSET} 3000 CUDA_DEFLATE_PART)
    string(REPLACE "\\" "\\\\" CUDA_DEFLATE_PART "${CUDA_DEFLATE_PART}")
    string(REPLACE "\"" "\\\"" CUDA_DEFLATE_PART "${CUDA_DEFLATE_PART}")
    string(REPLACE "\n" "\\n" CUDA_DEFLATE_PART "${CUDA_DEFLATE_PART}")
    string(APPEND CUDA_DEFLATE_PARTS "\"${CUDA_DEFLATE_PART}\",\n")
    math(EXPR CUDA_DEFLATE_OFFSET "${CUDA_DEFLATE_OFFSET} + 3000")
endwhile()
string(APPEND CUDA_DEFLATE_PARTS "NULL};\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cuda_deflate_image.h" "${CUDA_DEFLATE_PARTS}")
add_library(paraseal_native SHARED
    src/filesystem/catalog.c
    src/filesystem/path.c
    src/monitoring/activity.c
    src/scheduling/provider.c
    src/scheduling/workload.c
    src/archive/archive.c
    src/archive/zip_single.c
    src/archive/zip_cuda.c
    src/archive/unzip_cuda.c
    src/archive/zip_folder.c
    src/archive/unzip_folder.c
    src/archive/file_format.c
    src/archive/process_file.c
    src/archive/output/atomic_publish.c
    src/archive/verification/sha256.c
    src/archive/processing/worker_pool.c
    src/compression/compress_block.c
    src/compression/techniques/delta.c
    src/compression/techniques/delta_cuda.c
    src/compression/techniques/deflate_cuda.c
    src/compression/techniques/run_length.c
    src/decompression/decompress_block.c
    src/decompression/techniques/delta.c
    src/decompression/techniques/run_length.c
    src/encryption/encrypt_record.c
    src/encryption/techniques/aes_256_gcm.c
    src/encryption/techniques/chacha20_poly1305.c
    src/encryption/techniques/seal_with_aead.c
    src/decryption/decrypt_record.c
    src/decryption/techniques/aes_256_gcm.c
    src/decryption/techniques/chacha20_poly1305.c
    src/decryption/techniques/open_with_aead.c
    src/security/local_profile.c
    src/security/record_security.c
    src/security/psk_v1.c
    src/security/key_derivation/argon2id.c
    src/security/key_derivation/hkdf_sha256.c)
target_include_directories(paraseal_native PUBLIC include PRIVATE src "${CMAKE_CURRENT_BINARY_DIR}" ${LIBARCHIVE_INCLUDE_DIRS})
target_compile_definitions(paraseal_native PRIVATE PS_BUILD_DLL WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0602)
set_target_properties(paraseal_native PROPERTIES PREFIX "")
if(MINGW)
    find_file(PARASEAL_ZLIB_IMPORT libz.dll.a HINTS ${LIBARCHIVE_STATIC_LIBRARY_DIRS} REQUIRED)
    get_filename_component(PARASEAL_COMPILER_BIN "${CMAKE_C_COMPILER}" DIRECTORY)
    find_file(PARASEAL_ZLIB_RUNTIME zlib1.dll HINTS "${PARASEAL_COMPILER_BIN}" REQUIRED)
    list(REMOVE_ITEM LIBARCHIVE_STATIC_LIBRARIES z)
    target_link_libraries(paraseal_native PRIVATE OpenSSL::Crypto bcrypt pdh ${LIBARCHIVE_STATIC_LIBRARIES} "${PARASEAL_ZLIB_IMPORT}")
    add_custom_command(TARGET paraseal_native POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PARASEAL_ZLIB_RUNTIME}" "$<TARGET_FILE_DIR:paraseal_native>")
else()
    target_link_libraries(paraseal_native PRIVATE OpenSSL::Crypto ZLIB::ZLIB bcrypt pdh ${LIBARCHIVE_STATIC_LIBRARIES})
endif()
if(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # Statically link GNU OpenMP and its POSIX runtime so the published app needs no MinGW PATH.
    target_compile_options(paraseal_native PRIVATE -fopenmp -Wall -Wextra -Wpedantic -Wconversion)
    target_link_options(paraseal_native PRIVATE -static -static-libgcc)
    target_link_libraries(paraseal_native PRIVATE gomp winpthread)
else()
    target_link_libraries(paraseal_native PRIVATE OpenMP::OpenMP_C)
endif()

add_executable(paraseal src/command_line/main.c src/filesystem/path.c)
target_include_directories(paraseal PRIVATE src)
target_compile_definitions(paraseal PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0602)
target_link_libraries(paraseal PRIVATE paraseal_native)
if(MINGW)
    target_link_options(paraseal PRIVATE -municode -static -static-libgcc)
endif()

if(PARASEAL_ENABLE_MPI)
    add_executable(paraseal_mpi_histogram src/file_analysis/byte_histogram.c)
    add_executable(paraseal_mpi_zip src/archive/mpi_zip.c src/archive/mpi_zip_common.c src/archive/output/atomic_publish.c src/filesystem/path.c)
    add_executable(paraseal_mpi_folder_zip src/archive/mpi_folder_zip.c src/archive/mpi_zip_common.c src/archive/output/atomic_publish.c src/filesystem/path.c)
    target_include_directories(paraseal_mpi_zip PRIVATE include src)
    target_include_directories(paraseal_mpi_folder_zip PRIVATE include src)
    target_compile_definitions(paraseal_mpi_zip PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0602)
    target_compile_definitions(paraseal_mpi_folder_zip PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0602)
    target_link_libraries(paraseal_mpi_zip PRIVATE ZLIB::ZLIB bcrypt)
    target_link_libraries(paraseal_mpi_folder_zip PRIVATE ZLIB::ZLIB bcrypt)
    if(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(paraseal_mpi_zip PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
        target_compile_options(paraseal_mpi_folder_zip PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
    endif()
    if(MINGW AND DEFINED ENV{MSMPI_LIB64})
        # FindMPI does not infer the MS-MPI SDK for every MinGW distribution.
        cmake_path(CONVERT "$ENV{MSMPI_LIB64}" TO_CMAKE_PATH_LIST msmpi_lib_dir NORMALIZE)
        get_filename_component(msmpi_sdk "${msmpi_lib_dir}/../.." ABSOLUTE)
        find_path(MSMPI_HEADER_DIR mpi.h HINTS ENV MSMPI_INC "${msmpi_sdk}/Include" REQUIRED)
        find_file(MSMPI_IMPORT_LIBRARY msmpi.lib HINTS "${msmpi_lib_dir}" REQUIRED)
        find_program(MPIEXEC_EXECUTABLE mpiexec REQUIRED)
        target_include_directories(paraseal_mpi_histogram PRIVATE "${MSMPI_HEADER_DIR}")
        target_link_libraries(paraseal_mpi_histogram PRIVATE "${MSMPI_IMPORT_LIBRARY}")
        target_include_directories(paraseal_mpi_zip PRIVATE "${MSMPI_HEADER_DIR}")
        target_link_libraries(paraseal_mpi_zip PRIVATE "${MSMPI_IMPORT_LIBRARY}")
        target_include_directories(paraseal_mpi_folder_zip PRIVATE "${MSMPI_HEADER_DIR}")
        target_link_libraries(paraseal_mpi_folder_zip PRIVATE "${MSMPI_IMPORT_LIBRARY}")
        set(MPIEXEC_NUMPROC_FLAG "-n")
    else()
        find_package(MPI REQUIRED COMPONENTS C)
        target_link_libraries(paraseal_mpi_histogram PRIVATE MPI::MPI_C)
        target_link_libraries(paraseal_mpi_zip PRIVATE MPI::MPI_C)
        target_link_libraries(paraseal_mpi_folder_zip PRIVATE MPI::MPI_C)
    endif()
    set(PARASEAL_MPIEXEC "${MPIEXEC_EXECUTABLE}" PARENT_SCOPE)
    set(PARASEAL_MPIEXEC_NUMPROC_FLAG "${MPIEXEC_NUMPROC_FLAG}" PARENT_SCOPE)
endif()
