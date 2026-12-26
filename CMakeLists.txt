cmake_minimum_required(VERSION 3.24)
project(ParaSealPDC VERSION 0.1.0 LANGUAGES C)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED YES)
set(CMAKE_C_EXTENSIONS NO)
include(CTest)
option(PARASEAL_ENABLE_MPI "Build the MPI-IO histogram worker" OFF)
option(PARASEAL_ENABLE_CUDA_TESTS "Run tests requiring a compatible CUDA device" OFF)
option(PARASEAL_ENABLE_PSK_INTEROP_TESTS "Run PSK interoperability tests requiring Python cryptography" OFF)
add_subdirectory(backend)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME native.integration
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/integration.py"
                "$<TARGET_FILE:paraseal_native>")
    add_test(NAME native.secure_archive
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/secure_archive.py"
                "$<TARGET_FILE:paraseal_native>")
    add_test(NAME native.job_activity
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/job_activity.py"
                "$<TARGET_FILE:paraseal_native>")
    add_test(NAME native.folder_zip
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/folder_zip.py"
                "$<TARGET_FILE:paraseal_native>")
    add_test(NAME native.scheduler
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/scheduler.py"
                "$<TARGET_FILE:paraseal_native>")
    add_test(NAME native.file_formats
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/file_formats.py"
                "$<TARGET_FILE:paraseal_native>")
    set_tests_properties(native.integration native.secure_archive native.job_activity native.folder_zip native.scheduler native.file_formats PROPERTIES TIMEOUT 60)
    if(PARASEAL_ENABLE_CUDA_TESTS)
        add_test(NAME cuda.rle COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/cuda_rle.py")
        add_test(NAME cuda.archive COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/cuda_archive.py" "$<TARGET_FILE:paraseal_native>")
        add_test(NAME cuda.zip COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/cuda_zip.py" "$<TARGET_FILE:paraseal_native>")
        set_tests_properties(cuda.rle cuda.archive cuda.zip PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    endif()
    if(PARASEAL_ENABLE_PSK_INTEROP_TESTS)
        add_test(NAME native.psk_v1 COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/native/psk_v1.py" "$<TARGET_FILE:paraseal_native>")
        set_tests_properties(native.psk_v1 PROPERTIES TIMEOUT 120)
    endif()
    if(PARASEAL_ENABLE_MPI)
        add_test(NAME mpi.histogram
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/mpi/histogram.py"
                    "${PARASEAL_MPIEXEC}" "${PARASEAL_MPIEXEC_NUMPROC_FLAG}"
                    "$<TARGET_FILE:paraseal_mpi_histogram>")
        set_tests_properties(mpi.histogram PROPERTIES TIMEOUT 85)
        add_test(NAME mpi.archive
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/mpi/archive.py"
                    "${PARASEAL_MPIEXEC}" "${PARASEAL_MPIEXEC_NUMPROC_FLAG}"
                    "$<TARGET_FILE:paraseal_mpi_zip>" "$<TARGET_FILE:paraseal_native>")
        set_tests_properties(mpi.archive PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
        add_test(NAME mpi.folder_archive
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/mpi/folder_archive.py"
                    "${PARASEAL_MPIEXEC}" "${PARASEAL_MPIEXEC_NUMPROC_FLAG}"
                    "$<TARGET_FILE:paraseal_mpi_folder_zip>" "$<TARGET_FILE:paraseal_native>")
        set_tests_properties(mpi.folder_archive PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    endif()
endif()
