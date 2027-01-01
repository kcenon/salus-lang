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
include(GNUInstallDirs)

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

set(SALUS_LAYER_INCLUDE_DIRS
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/frontend"
  "${CMAKE_CURRENT_SOURCE_DIR}/typeck"
  "${CMAKE_CURRENT_SOURCE_DIR}/mir"
  "${CMAKE_CURRENT_SOURCE_DIR}/codegen"
  "${CMAKE_CURRENT_SOURCE_DIR}/runtime"
  "${CMAKE_CURRENT_SOURCE_DIR}/cli"
)

function(salus_add_compiler_layer target_name)
  add_library(${target_name} OBJECT ${ARGN})
  target_include_directories(${target_name} PUBLIC ${SALUS_LAYER_INCLUDE_DIRS})
  target_compile_options(${target_name} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
    ${SALUS_COMPILER_FRAME_FLAGS}
    $<$<NOT:$<BOOL:${MSVC}>>:-ffp-contract=off>
    ${SALUS_INST_COMPILE_FLAGS}
  )
  target_link_libraries(${target_name} PUBLIC Threads::Threads)
  if(SALUS_ENABLE_COVERAGE)
    # Match tools/coverage.py.
    target_compile_options(${target_name} PRIVATE -O0 -fprofile-instr-generate -fcoverage-mapping)
  endif()
endfunction()

salus_add_compiler_layer(salus_frontend_obj
  frontend/parse.cpp
  frontend/parse_expr.cpp
  frontend/project.cpp
  frontend/modules.cpp
  frontend/format.cpp
  frontend/units.cpp
  frontend/i32.cpp
  frontend/spatial.cpp
  frontend/navigation.cpp
)

salus_add_compiler_layer(salus_typeck_obj
  typeck/ownership.cpp
  typeck/ownership_liveness.cpp
  typeck/engine_types.cpp
  typeck/engine_interpreter.cpp
  typeck/engine_checker_decls.cpp
  typeck/engine_checker_generics.cpp
  typeck/engine_checker_concepts.cpp
  typeck/engine_checker_safety.cpp
  typeck/engine_checker_expr.cpp
  typeck/engine_checker_match.cpp
  typeck/engine_checker_calls.cpp
  typeck/engine_checker_builtins.cpp
  typeck/engine.cpp
)

salus_add_compiler_layer(salus_mir_obj
  mir/mir_lower.cpp
  mir/mir_lower_expr.cpp
  mir/mir_precision.cpp
  mir/mir_vm.cpp
  mir/mir_vm_ops.cpp
  mir/mir_repl.cpp
  mir/mir_verify.cpp
  mir/mir_breakpoints.cpp
  mir/reload_interface.cpp
  mir/mir_reload.cpp
  mir/mir_debug.cpp
  mir/replay_fingerprint.cpp
  mir/schedule_path.cpp
  mir/schedule_tape.cpp
  mir/recording.cpp
  mir/recording_file.cpp
)

salus_add_compiler_layer(salus_codegen_obj
  codegen/mir_llvm_support.cpp
  codegen/mir_llvm_layout.cpp
  codegen/mir_llvm_expr.cpp
  codegen/mir_llvm_coro.cpp
  codegen/mir_llvm_ffi.cpp
  codegen/mir_llvm.cpp
  codegen/native_build.cpp
)

salus_add_compiler_layer(salus_runtime_support_obj
  runtime/scalar_io.cpp
  runtime/io_reactor.cpp
  runtime/live_io.cpp
  runtime/scheduler.cpp
  runtime/cpu_job_pool.cpp
  runtime/native_text.cpp
  runtime/native_arrays.cpp
  runtime/native_object.cpp
)

salus_add_compiler_layer(salus_cli_obj
  cli/cli_recording.cpp
  cli/cli_dap.cpp
  cli/cli_test.cpp
  cli/cli_trace.cpp
  cli/cli_impact.cpp
  cli/lsp_protocol.cpp
  cli/lsp_index.cpp
  cli/lsp_handlers.cpp
  cli/cli_pkg.cpp
  cli/cli_report.cpp
  cli/cli_sbom.cpp
  cli/cli_evidence.cpp
  cli/git_history.cpp
  cli/repl.cpp
)

add_library(salus_compiler_lib STATIC
  $<TARGET_OBJECTS:salus_frontend_obj>
  $<TARGET_OBJECTS:salus_typeck_obj>
  $<TARGET_OBJECTS:salus_mir_obj>
  $<TARGET_OBJECTS:salus_codegen_obj>
  $<TARGET_OBJECTS:salus_runtime_support_obj>
  $<TARGET_OBJECTS:salus_cli_obj>
  third_party/monocypher/monocypher.c
)
target_include_directories(salus_compiler_lib PUBLIC ${SALUS_LAYER_INCLUDE_DIRS})
target_compile_options(salus_compiler_lib PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
  ${SALUS_COMPILER_FRAME_FLAGS}
  ${SALUS_INST_COMPILE_FLAGS}
)
target_link_libraries(salus_compiler_lib PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_link_options(salus_compiler_lib PUBLIC ${SALUS_INST_LINK_FLAGS})

add_executable(salus cli/main.cpp)
target_compile_options(salus PRIVATE ${SALUS_WARN_FLAGS} ${SALUS_COMPILER_FRAME_FLAGS} ${SALUS_INST_COMPILE_FLAGS})
target_link_libraries(salus PRIVATE salus_compiler_lib)
target_link_options(salus PRIVATE ${SALUS_INST_LINK_FLAGS})

if(SALUS_ENABLE_COVERAGE)
  foreach(target salus_compiler_lib salus)
    target_compile_options(${target} PRIVATE -O0 -fprofile-instr-generate -fcoverage-mapping)
  endforeach()
  target_link_options(salus_compiler_lib PUBLIC -fprofile-instr-generate -fcoverage-mapping)
endif()

set(SALUS_RT_SOURCES
  runtime/native_runtime.cpp
  runtime/native_live_io.cpp
  runtime/native_arrays.cpp
  runtime/native_object.cpp
  runtime/native_owned.cpp
  runtime/native_sync.cpp
  runtime/native_observe.cpp
  runtime/native_tasks.cpp
  runtime/native_text.cpp
  runtime/native_record.cpp
  runtime/native_rt_pool.cpp
  mir/recording.cpp
  mir/recording_file.cpp
  mir/replay_fingerprint.cpp
  mir/schedule_path.cpp
  mir/schedule_tape.cpp
  runtime/scheduler.cpp
  runtime/cpu_job_pool.cpp
  runtime/task_runtime.cpp
  runtime/scalar_io.cpp
  runtime/io_reactor.cpp
  runtime/live_io.cpp
  frontend/spatial.cpp
  third_party/monocypher/monocypher.c
)

add_library(salus_rt STATIC ${SALUS_RT_SOURCES})
target_include_directories(salus_rt PUBLIC ${SALUS_LAYER_INCLUDE_DIRS})
target_compile_options(salus_rt PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
  ${SALUS_RT_FRAME_FLAGS}
  $<$<NOT:$<BOOL:${MSVC}>>:-fPIC -ffunction-sections -fdata-sections -fstack-protector-strong -ffp-contract=off>
  $<$<AND:$<NOT:$<BOOL:${MSVC}>>,$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>>:-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2>
  ${SALUS_INST_COMPILE_FLAGS}
)
target_link_libraries(salus_rt PUBLIC Threads::Threads)
target_link_options(salus_rt PUBLIC ${SALUS_INST_LINK_FLAGS})

if(SALUS_ENABLE_COVERAGE)
  add_library(salus_rt_cov STATIC ${SALUS_RT_SOURCES})
  set_target_properties(salus_rt_cov PROPERTIES OUTPUT_NAME salus_rt_cov)
  target_include_directories(salus_rt_cov PUBLIC ${SALUS_LAYER_INCLUDE_DIRS})
  target_compile_options(salus_rt_cov PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:${SALUS_WARN_FLAGS}>
    -Wframe-larger-than=16384
    $<$<NOT:$<BOOL:${MSVC}>>:-fPIC -ffp-contract=off>
    $<$<COMPILE_LANGUAGE:CXX>:-O0 -fprofile-instr-generate -fcoverage-mapping>
  )
  target_link_libraries(salus_rt_cov PUBLIC Threads::Threads)
endif()

install(TARGETS salus
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(TARGETS salus_rt
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/salus"
)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../stdlib/salus")
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../../stdlib/salus"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/salus/stdlib"
  )
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/abi")
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/abi"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/salus/runtime"
  )
endif()
foreach(_salus_notice LICENSE NOTICE TRADEMARKS.md THIRD-PARTY-NOTICES.txt)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../${_salus_notice}")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../${_salus_notice}"
      DESTINATION "${CMAKE_INSTALL_DATADIR}/salus"
    )
  endif()
endforeach()

set(SALUS_PKG_VERSION "0.3.0-alpha.1")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" _salus_version_raw)
  string(STRIP "${_salus_version_raw}" SALUS_PKG_VERSION)
endif()
set(CPACK_PACKAGE_NAME "salus")
set(CPACK_PACKAGE_VERSION "${SALUS_PKG_VERSION}")
set(CPACK_GENERATOR "TGZ")
include(CPack)
