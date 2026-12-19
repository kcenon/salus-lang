cmake_minimum_required(VERSION 3.20)
project(salus_prototype LANGUAGES C CXX)

if(WIN32)
  message(FATAL_ERROR
    "Salus v0.x/v1 targets POSIX hosts only (x86_64-unknown-linux-gnu, "
    "aarch64-unknown-linux-gnu, aarch64-apple-darwin). Windows builds are "
    "unsupported (see docs/adr/adr-013-posix-v1-platform-policy.md; use WSL2 or Linux Docker).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SALUS_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(SALUS_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(SALUS_ENABLE_MSAN "Enable MemorySanitizer (Linux Clang)" OFF)
option(SALUS_ENABLE_COVERAGE "Enable LLVM source-based coverage of the compiler" OFF)
option(SALUS_ENABLE_FUZZER "Enable libFuzzer instrumentation (fuzzer-no-link)" OFF)
option(SALUS_REPRODUCIBLE "Enable deterministic reproducible build flags" OFF)

find_package(Threads REQUIRED)

set(SALUS_WARN_FLAGS)
set(SALUS_COMPILER_FRAME_FLAGS)
set(SALUS_RT_FRAME_FLAGS)
if(NOT MSVC)
  list(APPEND SALUS_WARN_FLAGS -Wall -Wextra -Wpedantic)
  list(APPEND SALUS_COMPILER_FRAME_FLAGS -Wframe-larger-than=65536)
  if(SALUS_ENABLE_ASAN OR SALUS_ENABLE_TSAN OR SALUS_ENABLE_MSAN OR SALUS_ENABLE_FUZZER)
    list(APPEND SALUS_RT_FRAME_FLAGS -Wframe-larger-than=16384)
  else()
    list(APPEND SALUS_RT_FRAME_FLAGS -Wframe-larger-than=8192)
  endif()
  if(SALUS_REPRODUCIBLE OR DEFINED ENV{SOURCE_DATE_EPOCH})
    list(APPEND SALUS_WARN_FLAGS "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=." -frandom-seed=salus)
  endif()
endif()

set(SALUS_INST_COMPILE_FLAGS)
set(SALUS_INST_LINK_FLAGS)

if(SALUS_ENABLE_ASAN)
  list(APPEND SALUS_INST_COMPILE_FLAGS -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  list(APPEND SALUS_INST_LINK_FLAGS -fsanitize=address,undefined)
endif()

if(SALUS_ENABLE_TSAN)
  list(APPEND SALUS_INST_COMPILE_FLAGS -O1 -g -fsanitize=thread -fno-omit-frame-pointer)
  list(APPEND SALUS_INST_LINK_FLAGS -fsanitize=thread)
endif()

if(SALUS_ENABLE_MSAN)
  list(APPEND SALUS_INST_COMPILE_FLAGS -O1 -g -fsanitize=memory -fsanitize-memory-track-origins -fno-omit-frame-pointer)
  list(APPEND SALUS_INST_LINK_FLAGS -fsanitize=memory)
endif()

if(SALUS_ENABLE_FUZZER)
  list(APPEND SALUS_INST_COMPILE_FLAGS -O1 -g -fsanitize=fuzzer-no-link)
  list(APPEND SALUS_INST_LINK_FLAGS -fsanitize=fuzzer-no-link)
endif()

set(SALUS_COMPILER_LIB_SOURCES
  parse.cpp
  project.cpp
  modules.cpp
  format.cpp
  units.cpp
  i32.cpp
  scalar_io.cpp
  io_reactor.cpp
  live_io.cpp
  spatial.cpp
  ownership.cpp
  replay_fingerprint.cpp
  schedule_path.cpp
  schedule_tape.cpp
  recording.cpp
  recording_file.cpp
  cli_recording.cpp
  cli_test.cpp
  cli_trace.cpp
  cli_impact.cpp
  cli_lsp.cpp
  cli_pkg.cpp
  cli_sbom.cpp
  git_history.cpp
  scheduler.cpp
  cpu_job_pool.cpp
  task_runtime.cpp
  engine_types.cpp
  engine_interpreter.cpp
  engine_checker_decls.cpp
  engine_checker_expr.cpp
  engine_checker_calls.cpp
  engine.cpp
  repl.cpp
  navigation.cpp
  mir_lower.cpp
  mir_vm.cpp
  mir_breakpoints.cpp
  reload_interface.cpp
  mir_reload.cpp
  mir_debug.cpp
  mir_llvm_support.cpp
  mir_llvm.cpp
  native_build.cpp
  native_text.cpp
  native_arrays.cpp
  native_object.cpp
  third_party/monocypher/monocypher.c
)

add_library(salus_compiler_lib STATIC ${SALUS_COMPILER_LIB_SOURCES})
target_include_directories(salus_compiler_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(salus_compiler_lib PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
  ${SALUS_COMPILER_FRAME_FLAGS}
  ${SALUS_INST_COMPILE_FLAGS}
)
target_link_libraries(salus_compiler_lib PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_link_options(salus_compiler_lib PUBLIC ${SALUS_INST_LINK_FLAGS})

add_executable(salus main.cpp)
target_compile_options(salus PRIVATE ${SALUS_WARN_FLAGS} ${SALUS_COMPILER_FRAME_FLAGS} ${SALUS_INST_COMPILE_FLAGS})
target_link_libraries(salus PRIVATE salus_compiler_lib)
target_link_options(salus PRIVATE ${SALUS_INST_LINK_FLAGS})

if(SALUS_ENABLE_COVERAGE)
  # Match tools/coverage.py. The native driver links salus_rt into user programs
  # without the LLVM profiling runtime, so only instrument the compiler itself.
  foreach(target salus_compiler_lib salus)
    target_compile_options(${target} PRIVATE -O0 -g -fprofile-instr-generate -fcoverage-mapping)
  endforeach()
  target_link_options(salus_compiler_lib PUBLIC -fprofile-instr-generate -fcoverage-mapping)
endif()

set(SALUS_RT_SOURCES
  native_runtime.cpp
  native_live_io.cpp
  native_arrays.cpp
  native_object.cpp
  native_owned.cpp
  native_sync.cpp
  native_observe.cpp
  native_tasks.cpp
  native_text.cpp
  native_record.cpp
  native_rt_pool.cpp
  native_rt_exec.cpp
  recording.cpp
  recording_file.cpp
  replay_fingerprint.cpp
  schedule_path.cpp
  schedule_tape.cpp
  scheduler.cpp
  cpu_job_pool.cpp
  task_runtime.cpp
  scalar_io.cpp
  io_reactor.cpp
  live_io.cpp
  spatial.cpp
  third_party/monocypher/monocypher.c
)

add_library(salus_rt STATIC ${SALUS_RT_SOURCES})
target_include_directories(salus_rt PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(salus_rt PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
  ${SALUS_RT_FRAME_FLAGS}
  $<$<NOT:$<BOOL:${MSVC}>>:-fPIC -fstack-protector-strong>
  $<$<AND:$<NOT:$<BOOL:${MSVC}>>,$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>>:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2>
  ${SALUS_INST_COMPILE_FLAGS}
)
target_link_libraries(salus_rt PUBLIC Threads::Threads)
target_link_options(salus_rt PUBLIC ${SALUS_INST_LINK_FLAGS})
