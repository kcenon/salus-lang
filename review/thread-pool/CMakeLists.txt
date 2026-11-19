cmake_minimum_required(VERSION 3.20)
project(salus_job_review LANGUAGES CXX)

set(THREAD_SYSTEM_SOURCE_DIR "" CACHE PATH "Local checkout of kcenon/thread_system")
if(NOT EXISTS "${THREAD_SYSTEM_SOURCE_DIR}/include/kcenon/thread/core/thread_pool.h")
  message(FATAL_ERROR "Set THREAD_SYSTEM_SOURCE_DIR to the thread_system checkout")
endif()
set(THREAD_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "Build upstream integration tests")
set(BUILD_TESTING OFF CACHE BOOL "Build upstream tests")
add_subdirectory("${THREAD_SYSTEM_SOURCE_DIR}" upstream EXCLUDE_FROM_ALL)

add_executable(salus_job_review measure.cpp)
target_compile_features(salus_job_review PRIVATE cxx_std_20)
target_link_libraries(salus_job_review PRIVATE thread_system)

add_executable(salus_worker_preferences worker_preferences.cpp)
target_compile_features(salus_worker_preferences PRIVATE cxx_std_20)
target_link_libraries(salus_worker_preferences PRIVATE thread_system)
