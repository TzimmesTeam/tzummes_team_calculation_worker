cmake_minimum_required(VERSION 3.18)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(cashflow LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cashflow_domain src/domain/calc.cpp src/domain/calendar.cpp src/domain/prepayment.cpp src/domain/rates.cpp)
target_include_directories(cashflow_domain PUBLIC include)
target_compile_features(cashflow_domain PUBLIC cxx_std_20)
add_library(cashflow_application STATIC src/application/process_batch.cpp src/application/task.cpp)
target_link_libraries(cashflow_application PUBLIC cashflow_domain)
add_library(cashflow_rates src/adapters/rates/json.cpp src/adapters/rates/file_rate_source.cpp)
target_link_libraries(cashflow_rates PUBLIC cashflow_application)

include(CTest)
if(BUILD_TESTING AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_calendar.cpp)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.14.0
        URL_HASH SHA256=8ad598c73ad796e0d8280b082cebd82a630d73e73cd3c70057938a6501bba5d7
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    add_executable(worker_tests tests/test_calendar.cpp tests/test_process_batch.cpp)
    target_link_libraries(worker_tests PRIVATE cashflow_application GTest::gtest_main)

    include(GoogleTest)
    gtest_discover_tests(worker_tests)
endif()
option(BUILD_WORKER_SERVICE "Build the native Cashflow + PV JetStream worker" OFF)
if(BUILD_WORKER_SERVICE)
    set(PV_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tzummes_team_pv_worker" CACHE PATH "PV worker checkout")
    set(ARROW_ROOT "" CACHE PATH "PyArrow directory containing include/ and shared C++ libraries")
    find_path(ARROW_INCLUDE_DIR arrow/api.h HINTS "${ARROW_ROOT}/include" REQUIRED)
    find_library(ARROW_LIBRARY NAMES arrow libarrow.so.2600 HINTS "${ARROW_ROOT}" REQUIRED)
    find_library(PARQUET_LIBRARY NAMES parquet libparquet.so.2600 HINTS "${ARROW_ROOT}" REQUIRED)
    find_package(CURL REQUIRED)
    find_package(OpenSSL REQUIRED)
    find_package(Protobuf 3.15 REQUIRED)
    protobuf_generate_cpp(PROTO_SRC PROTO_HDR contracts/cashflow.proto)
    add_library(cashflow_wire STATIC ${PROTO_SRC} ${PROTO_HDR})
    target_include_directories(cashflow_wire SYSTEM PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(cashflow_wire PUBLIC protobuf::libprotobuf)
    find_package(PostgreSQL REQUIRED)
    find_package(OpenMP REQUIRED)
    find_path(NATS_INCLUDE_DIR nats/nats.h REQUIRED)
    find_library(NATS_LIBRARY NAMES nats REQUIRED)

    include(cmake/YaFFRates.cmake)
    add_yaff_rates()

    set(PV_BUILD_TESTS OFF)
    set(PV_BUILD_ARROW ON)
    set(PV_ARROW_ROOT "${ARROW_ROOT}")
    add_subdirectory("${PV_SOURCE_DIR}" pv EXCLUDE_FROM_ALL)
    add_library(cashflow_adapters
        src/adapters/nats/broker.cpp
        src/adapters/nats/task_contract.cpp
        src/adapters/s3/parquet_source.cpp
        src/adapters/s3/result_store.cpp
        src/adapters/arrow/cashflow_arrow.cpp
        src/adapters/arrow/pipeline.cpp
        src/adapters/postgres/result_store.cpp)
    target_include_directories(cashflow_adapters SYSTEM PRIVATE "${NATS_INCLUDE_DIR}")
    target_link_libraries(cashflow_adapters PUBLIC
        cashflow_application yaff_rates pv_arrow CURL::libcurl PostgreSQL::PostgreSQL
        PRIVATE cashflow_wire OpenSSL::Crypto "${PARQUET_LIBRARY}" "${NATS_LIBRARY}" OpenMP::OpenMP_CXX)
    target_compile_options(cashflow_adapters PRIVATE -Wall -Wextra -Wpedantic)
    add_executable(cashflow-worker src/main.cpp)
    target_link_libraries(cashflow-worker PRIVATE cashflow_adapters)
    target_compile_options(cashflow-worker PRIVATE -Wall -Wextra -Wpedantic)
    if(BUILD_TESTING AND TARGET GTest::gtest_main)
        add_executable(native_worker_tests tests/test_native_worker.cpp)
        target_include_directories(native_worker_tests SYSTEM PRIVATE "${ARROW_INCLUDE_DIR}")
        target_link_libraries(native_worker_tests PRIVATE cashflow_adapters cashflow_wire GTest::gtest_main
            "${ARROW_LIBRARY}" OpenMP::OpenMP_CXX)
        include(GoogleTest)
        gtest_discover_tests(native_worker_tests)
    endif()
endif()

# Keep the instrumented build separate from the production domain library.
option(BUILD_DEAL_TRACER "Configure standalone single-deal replay with Arrow" OFF)
if(BUILD_WORKER_SERVICE OR BUILD_DEAL_TRACER)
    find_path(ARROW_INCLUDE_DIR arrow/api.h HINTS "${ARROW_ROOT}/include" REQUIRED)
    find_library(ARROW_LIBRARY NAMES arrow libarrow.so.2600 HINTS "${ARROW_ROOT}" REQUIRED)
    add_executable(deal-trace EXCLUDE_FROM_ALL tools/deal_trace.cpp
        src/domain/calc.cpp src/domain/calendar.cpp src/domain/prepayment.cpp src/domain/rates.cpp
        src/adapters/arrow/cashflow_arrow.cpp)
    target_compile_definitions(deal-trace PRIVATE CASHFLOW_TRACE)
    target_include_directories(deal-trace PRIVATE include)
    target_include_directories(deal-trace SYSTEM PRIVATE "${ARROW_INCLUDE_DIR}")
    target_link_libraries(deal-trace PRIVATE "${ARROW_LIBRARY}")
endif()
