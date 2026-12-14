include_guard(GLOBAL)
include(FetchContent)

# Compile the unchanged header-only YaFF runtime. The upstream CMake project
# also builds the Protobuf compiler plugin, which this fixed layout does not use.
FetchContent_Declare(yaff_runtime
    # YaFF v0.1.0
    URL https://codeload.github.com/yandex/yaff/tar.gz/d664e07312581e933c7b6214c3e8e60cf192ddfb
    URL_HASH SHA256=d324d205fdbf8561b3d9750cf0157b20c264217a8a91d45ac6cf523a9da96a16
    SOURCE_SUBDIR header-only
)

function(add_yaff_rates)
    FetchContent_MakeAvailable(yaff_runtime)
    file(STRINGS "${yaff_runtime_SOURCE_DIR}/VERSION" PROJECT_VERSION LIMIT_COUNT 1)
    string(REPLACE "." ";" version_parts "${PROJECT_VERSION}")
    list(GET version_parts 0 PROJECT_VERSION_MAJOR)
    list(GET version_parts 1 PROJECT_VERSION_MINOR)
    list(GET version_parts 2 PROJECT_VERSION_PATCH)
    math(EXPR YAFF_VERSION_NUMBER
        "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")
    configure_file("${yaff_runtime_SOURCE_DIR}/include/yaff/version.h.in"
        "${CMAKE_CURRENT_BINARY_DIR}/yaff-generated/yaff/version.h" @ONLY)
    add_library(yaff_rates STATIC src/adapters/rates/yaff_rate_source.cpp)
    target_include_directories(yaff_rates SYSTEM PRIVATE
        "${yaff_runtime_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}/yaff-generated")
    target_link_libraries(yaff_rates PUBLIC cashflow_rates)
    add_executable(rates_to_yaff tools/rates_to_yaff.cpp)
    target_link_libraries(rates_to_yaff PRIVATE yaff_rates)

    if(BUILD_TESTING AND TARGET GTest::gtest_main)
        add_executable(yaff_rates_tests tests/test_yaff_rates.cpp)
        target_link_libraries(yaff_rates_tests PRIVATE yaff_rates GTest::gtest_main)
        target_compile_definitions(yaff_rates_tests PRIVATE
            ZIMMES_RATES_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tools/rates.json")
        include(GoogleTest)
        gtest_discover_tests(yaff_rates_tests)
    endif()
endfunction()
