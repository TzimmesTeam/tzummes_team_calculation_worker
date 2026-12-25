cmake_minimum_required(VERSION 3.18)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(pv VERSION 2.1.0 LANGUAGES CXX)

option(PV_BUILD_TESTS "Build PV tests" ON)
option(PV_BUILD_ARROW "Build the native Arrow adapter" OFF)
if(NOT DEFINED PV_ARROW_ROOT)
set(PV_ARROW_ROOT "" CACHE PATH "PyArrow installation directory")
endif()

add_library(pv_domain STATIC src/domain/prepared_curve.cpp)
target_compile_features(pv_domain PUBLIC cxx_std_20)
target_include_directories(pv_domain PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
add_library(pv_application STATIC src/application/discount.cpp src/application/curve_builder.cpp)
target_link_libraries(pv_application PUBLIC pv_domain)
install(TARGETS pv_domain pv_application ARCHIVE DESTINATION lib)
install(DIRECTORY include/pv/domain include/pv/application DESTINATION include/pv)

if(PV_BUILD_TESTS)
    include(FetchContent)
    FetchContent_Declare(googletest
            URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.14.0
        URL_HASH SHA256=8ad598c73ad796e0d8280b082cebd82a630d73e73cd3c70057938a6501bba5d7)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    enable_testing()
    add_executable(tests tests/test_discount.cpp)
    target_link_libraries(tests PRIVATE pv_application GTest::gtest_main)

    include(GoogleTest)
    gtest_discover_tests(tests)
endif()

if(PV_BUILD_ARROW)
    if(PV_ARROW_ROOT)
        file(GLOB pv_arrow_libraries "${PV_ARROW_ROOT}/libarrow.so*")
        if(NOT pv_arrow_libraries OR NOT EXISTS "${PV_ARROW_ROOT}/include/arrow/api.h")
            message(FATAL_ERROR "PV_ARROW_ROOT does not contain Arrow headers and libarrow.so")
        endif()
        list(GET pv_arrow_libraries 0 pv_arrow_library)
        add_library(Arrow::arrow_shared SHARED IMPORTED)
        set_target_properties(Arrow::arrow_shared PROPERTIES
                IMPORTED_LOCATION "${pv_arrow_library}"
                INTERFACE_INCLUDE_DIRECTORIES "${PV_ARROW_ROOT}/include")
    else()
        find_package(Arrow CONFIG REQUIRED)
    endif()

    add_library(pv_arrow STATIC src/adapters/arrow_adapter.cpp)
    install(TARGETS pv_arrow ARCHIVE DESTINATION lib)
    install(DIRECTORY include/pv/adapters DESTINATION include/pv)
    target_compile_features(pv_arrow PUBLIC cxx_std_20)
    target_link_libraries(pv_arrow PUBLIC pv_application Arrow::arrow_shared)

    if(PV_BUILD_TESTS)
        add_executable(pv_arrow_tests tests/test_arrow_adapter.cpp)
        target_link_libraries(pv_arrow_tests PRIVATE pv_arrow GTest::gtest_main)
        gtest_discover_tests(pv_arrow_tests)
    endif()
endif()
