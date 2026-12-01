# Bench build of PARSECS for the I2C stack comparison (bench/README.md).
# Included from PARSECS_RT_master/ and PARSECS_RT_slave/CMakeLists.txt. Does
# nothing unless the project is configured with -DBENCH=ON, so the normal
# build is unchanged.
#
#   cmake -DBENCH=ON [-DBENCH_CONFIG=C0] [-DBENCH_I2C_HZ=80000] ...
#   slave images: add -DCMAKE_C_FLAGS=-DPARSECS_SLAVE_INDEX=<0 comm|1 mobility|2 pm>

option(BENCH "Instrumented build for the I2C stack comparison" OFF)
set(BENCH_CONFIG "C0" CACHE STRING "Configuration name in the BOOT line (C0, C0_nohp, C0_80k)")
set(BENCH_I2C_HZ "" CACHE STRING "I2C clock for E10, e.g. 80000 (empty: 400 kHz from the .ioc)")

if (BENCH)
    get_filename_component(BENCH_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
    execute_process(COMMAND git rev-parse --short HEAD
                    WORKING_DIRECTORY "${BENCH_ROOT}"
                    OUTPUT_VARIABLE BENCH_GIT_HASH
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if (NOT BENCH_GIT_HASH)
        set(BENCH_GIT_HASH "unknown")
    endif ()
    set(BENCH_CFLAGS "${CMAKE_BUILD_TYPE} ${CMAKE_C_FLAGS} -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard")
    string(REGEX REPLACE " +" " " BENCH_CFLAGS "${BENCH_CFLAGS}")
    string(STRIP "${BENCH_CFLAGS}" BENCH_CFLAGS)
    add_compile_definitions(BENCH
                            BENCH_STACK="parsecs"
                            BENCH_CONFIG="${BENCH_CONFIG}"
                            BENCH_GIT_HASH="${BENCH_GIT_HASH}"
                            BENCH_CFLAGS="${BENCH_CFLAGS}")
    if (BENCH_I2C_HZ)
        add_compile_definitions(BENCH_I2C_HZ=${BENCH_I2C_HZ}U)
    endif ()
    include_directories(${BENCH_ROOT}/bench/common ${BENCH_ROOT}/bench/parsecs)
    # bench_*.c only: i2c_bytepipe*.c defines the HAL I2C callbacks, like PARSECS_Layer1.c
    file(GLOB BENCH_SOURCES CONFIGURE_DEPENDS
         ${BENCH_ROOT}/bench/common/bench_*.c
         ${BENCH_ROOT}/bench/parsecs/*.c)
    list(APPEND SOURCES ${BENCH_SOURCES})
    message(STATUS "Bench build: parsecs ${BENCH_CONFIG} git ${BENCH_GIT_HASH} i2c ${BENCH_I2C_HZ}")
endif ()
