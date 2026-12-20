cmake_minimum_required(VERSION 3.20)
project(salus_kcenon_adapters LANGUAGES C CXX)

if(WIN32)
    message(FATAL_ERROR
        "Salus kcenon runtime adapters target POSIX hosts only (x86_64-unknown-linux-gnu, "
        "aarch64-unknown-linux-gnu, aarch64-apple-darwin). Windows builds are unsupported "
        "(see docs/adr/adr-013-posix-v1-platform-policy.md; use WSL2 or Linux Docker).")
endif()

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
option(SALUS_ALLOW_FETCHCONTENT "Allow CMake FetchContent network downloads (disabled by default for pinned builds)" OFF)
option(SALUS_ALLOW_SYSTEM_SIMDUTF "Allow host-installed simdutf instead of pinned lock checkout" OFF)
if(NOT SALUS_ALLOW_FETCHCONTENT)
    set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)
    set(UNIFIED_ALLOW_FETCHCONTENT OFF CACHE BOOL "" FORCE)
endif()

option(SALUS_USE_KCENON_THREAD "Build kcenon::thread pool C ABI adapter" OFF)
option(SALUS_USE_KCENON_CONTAINER "Build kcenon::container framing C ABI adapter" OFF)
option(SALUS_USE_KCENON_LOGGER "Build kcenon::logger + monitoring observability C ABI adapter" OFF)
option(SALUS_USE_KCENON_DB "Build kcenon::database transactional C ABI adapter" OFF)
option(SALUS_USE_KCENON_NETWORK "Build kcenon::network TLS/HTTP C ABI adapter" OFF)
option(SALUS_USE_KCENON_PACS "Build kcenon::pacs + pacs_bridge DICOM/MWL C ABI adapter" OFF)
option(SALUS_ENABLE_SANITIZERS "Build Salus kcenon C ABI adapters with ASan and UBSan" OFF)
option(SALUS_ENABLE_FUZZER "Build Salus kcenon C ABI adapters and deps with libFuzzer coverage instrumentation" OFF)

if(SALUS_ENABLE_FUZZER AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

function(salus_apply_adapter_sanitizers target_name)
    if(SALUS_ENABLE_SANITIZERS)
        target_compile_options(${target_name} PRIVATE
            -O1 -g -fno-omit-frame-pointer
            -fsanitize=address,undefined -fno-sanitize-recover=all)
        target_link_options(${target_name} PUBLIC
            -fsanitize=address,undefined)
    endif()
    if(SALUS_ENABLE_FUZZER AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target_name} PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link)
        target_link_options(${target_name} PUBLIC -fsanitize=fuzzer-no-link)
    endif()
endfunction()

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

if(SALUS_USE_KCENON_THREAD OR SALUS_USE_KCENON_LOGGER OR SALUS_USE_KCENON_PACS)
    set(_SIMDUTF_DIR "${SALUS_KCENON_SRC_DIR}/simdutf")
    if(EXISTS "${_SIMDUTF_DIR}/CMakeLists.txt")
        set(_SALUS_SAVED_CXX_STANDARD ${CMAKE_CXX_STANDARD})
        set(_SALUS_SAVED_CXX_STANDARD_REQUIRED ${CMAKE_CXX_STANDARD_REQUIRED})
        set(_SALUS_SAVED_CXX_EXTENSIONS ${CMAKE_CXX_EXTENSIONS})
        set(SIMDUTF_TESTS OFF CACHE BOOL "" FORCE)
        set(SIMDUTF_BENCHMARKS OFF CACHE BOOL "" FORCE)
        set(SIMDUTF_TOOLS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${_SIMDUTF_DIR}" "${CMAKE_BINARY_DIR}/deps/simdutf" EXCLUDE_FROM_ALL)
        set(CMAKE_CXX_STANDARD ${_SALUS_SAVED_CXX_STANDARD})
        set(CMAKE_CXX_STANDARD_REQUIRED ${_SALUS_SAVED_CXX_STANDARD_REQUIRED})
        set(CMAKE_CXX_EXTENSIONS ${_SALUS_SAVED_CXX_EXTENSIONS})
        # Prevent downstream thread_system find_package(simdutf) from overriding the pinned checkout with host versions.
        set(CMAKE_DISABLE_FIND_PACKAGE_simdutf ON CACHE BOOL "Prevent host simdutf from overriding pinned checkout" FORCE)
        set(simdutf_VERSION "5.2.5" CACHE STRING "Pinned simdutf version from kcenon.lock.json" FORCE)
    elseif(SALUS_ALLOW_SYSTEM_SIMDUTF)
        if(APPLE)
            if(EXISTS "/opt/homebrew/opt/simdutf")
                list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/simdutf")
            elseif(EXISTS "/usr/local/opt/simdutf")
                list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/simdutf")
            endif()
        endif()
        find_package(simdutf 5.2.5 EXACT CONFIG QUIET)
    endif()
    if(NOT TARGET simdutf::simdutf AND NOT SALUS_ALLOW_FETCHCONTENT)
        message(FATAL_ERROR
            "Pinned simdutf 5.2.5 not found at ${_SIMDUTF_DIR} (SALUS_ALLOW_SYSTEM_SIMDUTF=${SALUS_ALLOW_SYSTEM_SIMDUTF}), "
            "and FetchContent network fallback is disabled (SALUS_ALLOW_FETCHCONTENT=OFF). "
            "Run tools/kcenon_deps.py --fetch --use-lock runtime/adapters/kcenon.lock.json first.")
    endif()
    set(_THREAD_DIR "${SALUS_KCENON_SRC_DIR}/thread_system")
    if(NOT EXISTS "${_THREAD_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "thread_system not found at ${_THREAD_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(BUILD_WITH_COMMON_SYSTEM ON CACHE BOOL "" FORCE)
    set(THREAD_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    set(THREAD_BUILD_ABI_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_THREAD_DIR}" "${CMAKE_BINARY_DIR}/deps/thread_system" EXCLUDE_FROM_ALL)
endif()

if(SALUS_USE_KCENON_THREAD)
    add_library(salus_rt_kcenon_pool STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_thread_pool.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_pool PRIVATE SALUS_USE_KCENON_THREAD=1)
    target_include_directories(salus_rt_kcenon_pool PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_pool PUBLIC thread_system)
    salus_apply_adapter_sanitizers(salus_rt_kcenon_pool)
endif()

if(SALUS_USE_KCENON_CONTAINER OR SALUS_USE_KCENON_PACS)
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
endif()

if(SALUS_USE_KCENON_CONTAINER)
    add_library(salus_rt_kcenon_container STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_container_adapter.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_container PRIVATE SALUS_USE_KCENON_CONTAINER=1)
    target_include_directories(salus_rt_kcenon_container PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_container PUBLIC container_system)
    salus_apply_adapter_sanitizers(salus_rt_kcenon_container)
endif()

if(SALUS_USE_KCENON_LOGGER)
    set(_LOGGER_DIR "${SALUS_KCENON_SRC_DIR}/logger_system")
    set(_MON_DIR "${SALUS_KCENON_SRC_DIR}/monitoring_system")
    if(NOT EXISTS "${_LOGGER_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "logger_system not found at ${_LOGGER_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    if(NOT EXISTS "${_MON_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "monitoring_system not found at ${_MON_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(LOGGER_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    set(LOGGER_WITH_SERVER OFF CACHE BOOL "" FORCE)
    set(LOGGER_WITH_ANALYSIS OFF CACHE BOOL "" FORCE)
    set(LOGGER_ENABLE_OTLP OFF CACHE BOOL "" FORCE)
    set(NO_VCPKG ON CACHE BOOL "" FORCE)
    add_subdirectory("${_LOGGER_DIR}" "${CMAKE_BINARY_DIR}/deps/logger_system" EXCLUDE_FROM_ALL)

    set(MONITORING_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MONITORING_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    set(MONITORING_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(MONITORING_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(MONITORING_WITH_THREAD_SYSTEM ON CACHE BOOL "" FORCE)
    set(MONITORING_WITH_LOGGER_SYSTEM OFF CACHE BOOL "" FORCE)
    set(MONITORING_WITH_NETWORK_SYSTEM OFF CACHE BOOL "" FORCE)
    set(MONITORING_WITH_GRPC OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_MON_DIR}" "${CMAKE_BINARY_DIR}/deps/monitoring_system" EXCLUDE_FROM_ALL)

    add_library(salus_rt_kcenon_observability STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_logger_monitoring_adapter.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_observability PRIVATE SALUS_USE_KCENON_LOGGER=1)
    target_include_directories(salus_rt_kcenon_observability PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_observability PUBLIC logger_system monitoring_system thread_system)
    salus_apply_adapter_sanitizers(salus_rt_kcenon_observability)
endif()

if(SALUS_USE_KCENON_DB)
    set(_DB_DIR "${SALUS_KCENON_SRC_DIR}/database_system")
    if(NOT EXISTS "${_DB_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "database_system not found at ${_DB_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(BUILD_DATABASE ON CACHE BOOL "" FORCE)
    set(BUILD_DATABASE_SAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_DATABASE_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_INTEGRATED_DATABASE OFF CACHE BOOL "" FORCE)
    set(USE_POSTGRESQL OFF CACHE BOOL "" FORCE)
    set(USE_SQLITE ON CACHE BOOL "" FORCE)
    set(USE_MONGODB OFF CACHE BOOL "" FORCE)
    set(USE_REDIS OFF CACHE BOOL "" FORCE)
    set(USE_OPENSSL OFF CACHE BOOL "" FORCE)
    set(USE_THREAD_SYSTEM OFF CACHE BOOL "" FORCE)
    set(USE_MONITORING_SYSTEM OFF CACHE BOOL "" FORCE)
    set(USE_CONTAINER_SYSTEM OFF CACHE BOOL "" FORCE)
    set(USE_UNIT_TEST OFF CACHE BOOL "" FORCE)
    set(DATABASE_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(DATABASE_BUILD_INTEGRATION_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_DB_DIR}" "${CMAKE_BINARY_DIR}/deps/database_system" EXCLUDE_FROM_ALL)

    add_library(salus_rt_kcenon_db STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_database_adapter.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_db PRIVATE SALUS_USE_KCENON_DB=1)
    target_include_directories(salus_rt_kcenon_db PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_db PUBLIC database)
    salus_apply_adapter_sanitizers(salus_rt_kcenon_db)
endif()

if(SALUS_USE_KCENON_NETWORK OR SALUS_USE_KCENON_PACS)
    set(_NET_DIR "${SALUS_KCENON_SRC_DIR}/network_system")
    if(NOT EXISTS "${_NET_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "network_system not found at ${_NET_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    set(KCENON_NETWORK_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(KCENON_NETWORK_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(KCENON_NETWORK_STRICT_DEPS OFF CACHE BOOL "" FORCE)
    if(SALUS_USE_KCENON_NETWORK OR SALUS_USE_KCENON_PACS)
        if(SALUS_USE_KCENON_NETWORK)
            set(KCENON_NETWORK_ENABLE_TLS ON CACHE BOOL "" FORCE)
        else()
            set(KCENON_NETWORK_ENABLE_TLS OFF CACHE BOOL "" FORCE)
        endif()
        if(NOT OPENSSL_ROOT_DIR
           AND DEFINED ENV{OPENSSL_ROOT_DIR}
           AND NOT "$ENV{OPENSSL_ROOT_DIR}" STREQUAL ""
           AND EXISTS "$ENV{OPENSSL_ROOT_DIR}")
            set(OPENSSL_ROOT_DIR "$ENV{OPENSSL_ROOT_DIR}" CACHE PATH "" FORCE)
        endif()
        if(APPLE AND NOT OPENSSL_ROOT_DIR)
            if(EXISTS "/opt/homebrew/opt/openssl@3")
                set(OPENSSL_ROOT_DIR "/opt/homebrew/opt/openssl@3" CACHE PATH "" FORCE)
            elseif(EXISTS "/usr/local/opt/openssl@3")
                set(OPENSSL_ROOT_DIR "/usr/local/opt/openssl@3" CACHE PATH "" FORCE)
            endif()
        endif()
        if(OPENSSL_ROOT_DIR
           AND EXISTS "${OPENSSL_ROOT_DIR}/lib/libssl.a"
           AND NOT EXISTS "${OPENSSL_ROOT_DIR}/lib/libssl.so"
           AND NOT EXISTS "${OPENSSL_ROOT_DIR}/lib/libssl.dylib")
            set(OPENSSL_USE_STATIC_LIBS ON)
        endif()
        if(SALUS_USE_KCENON_NETWORK)
            find_package(OpenSSL 3.5 REQUIRED)
        else()
            find_package(OpenSSL 3.0 REQUIRED)
        endif()
    else()
        set(KCENON_NETWORK_ENABLE_TLS OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${_NET_DIR}" "${CMAKE_BINARY_DIR}/deps/network_system" EXCLUDE_FROM_ALL)
endif()

if(SALUS_USE_KCENON_NETWORK)
    add_library(salus_rt_kcenon_net STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_network_adapter.cpp"
    )
    target_compile_definitions(salus_rt_kcenon_net PRIVATE SALUS_USE_KCENON_NETWORK=1)
    target_include_directories(salus_rt_kcenon_net PRIVATE "${SALUS_ABI_DIR}")
    if(SALUS_ENABLE_FUZZER)
        target_compile_definitions(salus_rt_kcenon_net PRIVATE SALUS_ENABLE_NET_FUZZ_HOOKS=1)
        target_include_directories(salus_rt_kcenon_net PRIVATE "${_NET_DIR}/src")
    endif()
    target_link_libraries(salus_rt_kcenon_net PUBLIC kcenon_network_facade kcenon_network_tls OpenSSL::SSL OpenSSL::Crypto)
    salus_apply_adapter_sanitizers(salus_rt_kcenon_net)
endif()

if(SALUS_USE_KCENON_PACS)
    set(_PACS_DIR "${SALUS_KCENON_SRC_DIR}/pacs_system")
    set(_BRIDGE_DIR "${SALUS_KCENON_SRC_DIR}/pacs_bridge")
    if(NOT EXISTS "${_PACS_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "pacs_system not found at ${_PACS_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    if(NOT EXISTS "${_BRIDGE_DIR}/include/pacs/bridge/mapping/hl7_dicom_mapper.h")
        message(FATAL_ERROR "pacs_bridge not found at ${_BRIDGE_DIR}. Run tools/kcenon_deps.py --fetch first.")
    endif()
    if(APPLE)
        if(EXISTS "/opt/homebrew/opt/icu4c")
            list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/icu4c")
        elseif(EXISTS "/usr/local/opt/icu4c")
            list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/icu4c")
        endif()
    endif()
    set(PACS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(PACS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(PACS_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(PACS_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(PACS_BUILD_STORAGE OFF CACHE BOOL "" FORCE)
    set(PACS_BUILD_CODECS OFF CACHE BOOL "" FORCE)
    set(PACS_WITH_REST_API OFF CACHE BOOL "" FORCE)
    set(PACS_WITH_OPENSSL OFF CACHE BOOL "" FORCE)
    set(PACS_WITH_NETWORK_SYSTEM OFF CACHE BOOL "" FORCE)
    set(KCENON_WITH_NETWORK_SYSTEM OFF CACHE BOOL "" FORCE)
    set(PACS_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_PACS_DIR}" "${CMAKE_BINARY_DIR}/deps/pacs_system" EXCLUDE_FROM_ALL)

    add_library(salus_pacs_dimse STATIC
        "${_PACS_DIR}/src/network/association.cpp"
        "${_PACS_DIR}/src/network/dicom_server.cpp"
        "${_PACS_DIR}/src/network/pdu_buffer_pool.cpp"
        "${_PACS_DIR}/src/network/pdu_decoder.cpp"
        "${_PACS_DIR}/src/network/pdu_encoder.cpp"
        "${_PACS_DIR}/src/network/dimse/dimse_message.cpp"
        "${_PACS_DIR}/src/network/detail/accept_worker.cpp"
        "${_PACS_DIR}/src/network/detail/dimse_framing.cpp"
        "${_PACS_DIR}/src/network/detail/tcp_stream.cpp"
        "${_PACS_DIR}/src/network/detail/tls_server.cpp"
        "${_PACS_DIR}/src/services/verification_scp.cpp"
        "${_PACS_DIR}/src/integration/thread_pool_adapter.cpp"
    )
    target_compile_definitions(salus_pacs_dimse PUBLIC PACS_WITH_TLS=1)
    target_include_directories(salus_pacs_dimse PUBLIC "${_PACS_DIR}/include")
    target_link_libraries(salus_pacs_dimse PUBLIC pacs_core pacs_encoding thread_system OpenSSL::SSL OpenSSL::Crypto)

    add_library(salus_pacs_bridge_hl7 STATIC
        "${_BRIDGE_DIR}/src/protocol/hl7/hl7_types.cpp"
        "${_BRIDGE_DIR}/src/protocol/hl7/hl7_message.cpp"
        "${_BRIDGE_DIR}/src/protocol/hl7/hl7_parser.cpp"
        "${_BRIDGE_DIR}/src/protocol/hl7/hl7_builder.cpp"
        "${_BRIDGE_DIR}/src/mapping/hl7_dicom_mapper.cpp"
        "${_BRIDGE_DIR}/src/tracing/span_wrapper.cpp"
        "${_BRIDGE_DIR}/src/tracing/trace_manager.cpp"
        "${_BRIDGE_DIR}/src/tracing/trace_propagation.cpp"
        "${_BRIDGE_DIR}/src/tracing/tracing_types.cpp"
        "${_BRIDGE_DIR}/src/tracing/exporter_factory.cpp"
    )
    target_compile_features(salus_pacs_bridge_hl7 PUBLIC cxx_std_23)
    target_include_directories(salus_pacs_bridge_hl7 PUBLIC "${_BRIDGE_DIR}/include")
    target_link_libraries(salus_pacs_bridge_hl7 PUBLIC common_system)

    add_library(salus_rt_kcenon_pacs STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/kcenon_pacs_bridge_adapter.cpp"
    )
    target_compile_features(salus_rt_kcenon_pacs PRIVATE cxx_std_23)
    target_compile_definitions(salus_rt_kcenon_pacs PRIVATE SALUS_USE_KCENON_PACS=1 PACS_WITH_TLS=1)
    target_include_directories(salus_rt_kcenon_pacs PRIVATE "${SALUS_ABI_DIR}")
    target_link_libraries(salus_rt_kcenon_pacs PUBLIC
        pacs_core
        pacs_encoding
        salus_pacs_dimse
        salus_pacs_bridge_hl7
        OpenSSL::SSL
        OpenSSL::Crypto
    )
    salus_apply_adapter_sanitizers(salus_rt_kcenon_pacs)
endif()
