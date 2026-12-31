cmake_minimum_required(VERSION 3.24)
project(libdeflate_cpp LANGUAGES C CXX)

include(FetchContent)
# Only the static library: no DLL, no libdeflate-gzip program. As a subproject it has no install rules.
set(LIBDEFLATE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_GZIP OFF CACHE BOOL "" FORCE)
FetchContent_Declare(libdeflate
    GIT_REPOSITORY https://github.com/ebiggers/libdeflate.git
    GIT_TAG        v1.27 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(libdeflate)

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

include(GNUInstallDirs)
add_library(libdeflate_cpp INTERFACE)
add_library(libdeflate_cpp::libdeflate_cpp ALIAS libdeflate_cpp) # same name as after find_package
target_include_directories(libdeflate_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # libdeflate_cpp/ first: our libdeflate.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libdeflate_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(libdeflate_cpp INTERFACE libdeflate_static)
target_compile_features(libdeflate_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(libdeflate_cpp CONFIG) + libdeflate_cpp::libdeflate_cpp.
install(FILES include/libdeflate.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# libdeflate.h, the library and the stand-ins in subdirectories, so they never overwrite another
# package's copy of the same files (a system libdeflate installs libdeflate.h and libdeflate.a too).
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libdeflate_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libdeflate_cpp/nonstd)
# libdeflate names its header by a relative path, which install() here would look for in this folder.
set_target_properties(libdeflate_static PROPERTIES PUBLIC_HEADER ${libdeflate_SOURCE_DIR}/libdeflate.h)
install(TARGETS libdeflate_cpp libdeflate_static EXPORT libdeflate_cpp-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/libdeflate_cpp
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libdeflate_cpp)
install(EXPORT libdeflate_cpp-targets NAMESPACE libdeflate_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libdeflate_cpp)
install(FILES cmake/libdeflate_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libdeflate_cpp)

enable_testing()
add_executable(libdeflate_test test/libdeflate_test.cpp)
target_link_libraries(libdeflate_test PRIVATE libdeflate_cpp)
add_test(NAME libdeflate_test COMMAND libdeflate_test)
