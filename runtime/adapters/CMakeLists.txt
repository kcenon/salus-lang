cmake_minimum_required(VERSION 3.20)
project(salus_kcenon_adapters LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static libraries for Salus native runtime" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)

set(SALUS_ABI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../abi")
set(SALUS_KCENON_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.salus-build/kcenon"
    CACHE PATH "Directory containing checked-out kcenon repositories")

option(SALUS_USE_KCENON_THREAD "Build kcenon::thread pool C ABI adapter" OFF)
option(SALUS_USE_KCENON_CONTAINER "Build kcenon::container framing C ABI adapter" OFF)

# Always wire common_system if present (Tier 0 dependency for all kcenon adapters).
set(_COMMON_DIR "${SALUS_KCENON_SRC_DIR}/common_system")
if(EXISTS "${_COMMON_DIR}/CMakeLists.txt")
    set(COMMON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(COMMON_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(COMMON_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(COMMON_SYSTEM_INCLUDE_DIR "${_COMMON_DIR}/include" CACHE PATH "" FORCE)
    add_subdirectory("${_COMMON_DIR}" "${CMAKE_BINARY_DIR}/deps/common_system" EXCLUDE_FROM_ALL)
elseif(EXISTS "${_COMMON_DIR}/include/kcenon/common/patterns/result.h")
    set(COMMON_SYSTEM_INCLUDE_DIR "${_COMMON_DIR}/include" CACHE PATH "" FORCE)
endif()

if(SALUS_USE_KCENON_THREAD)
    set(_THREAD_DIR "${SALUS_KCENON_SRC_DIR}/thread_system")
    if(NOT EXISTS "${_THREAD_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "thread_system not found at ${_THREAD_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(BUILD_WITH_COMMON_SYSTEM ON CACHE BOOL "" FORCE)
    set(THREAD_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    set(THREAD_BUILD_ABI_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_THREAD_DIR}" "${CMAKE_BINARY_DIR}/deps/thread_system" EXCLUDE_FROM_ALL)

    add_library(salus_rt_kcenon_pool STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_thread_pool.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_pool PRIVATE SALUS_USE_KCENON_THREAD=1)
    target_include_directories(salus_rt_kcenon_pool PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_pool PUBLIC thread_system)
endif()

if(SALUS_USE_KCENON_CONTAINER)
    set(_CONTAINER_DIR "${SALUS_KCENON_SRC_DIR}/container_system")
    if(NOT EXISTS "${_CONTAINER_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "container_system not found at ${_CONTAINER_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(BUILD_CONTAINERSYSTEM_AS_SUBMODULE ON CACHE BOOL "" FORCE)
    set(BUILD_WITH_COMMON_SYSTEM ON CACHE BOOL "" FORCE)
    set(COMMON_SYSTEM_ROOT "${_COMMON_DIR}" CACHE PATH "" FORCE)
    set(BUILD_CONTAINER_SAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_CONTAINER_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CONTAINER_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    set(CONTAINER_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_CONTAINER_DIR}" "${CMAKE_BINARY_DIR}/deps/container_system" EXCLUDE_FROM_ALL)

    add_library(salus_rt_kcenon_container STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_container_adapter.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_container PRIVATE SALUS_USE_KCENON_CONTAINER=1)
    target_include_directories(salus_rt_kcenon_container PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_container PUBLIC container_system)
endif()
