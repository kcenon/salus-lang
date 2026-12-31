# Salus 컴파일러 빌드다. GNU Make 3.81(macOS) 이상에서 이식 가능하다.
#
#   make                         $(BUILD_DIR)/salus 실행 파일을 만든다.
#   make test                    시제품 CLI·진단 카탈로그·예제·프런트엔드 단위 회귀 테스트를 실행한다.
#   make sanitized-runtime       salus build --sanitize-native용 런타임을 빌드한다.
#   make BUILD_DIR=build-asan CXXFLAGS="-O1 -g -fsanitize=address,undefined"
#   make clean

BUILD_DIR ?= build
CXXFLAGS  ?= -O2 -g
LDFLAGS   ?=
ifeq ($(shell uname -s),Linux)
NATIVE_LOADER_LIBS := -ldl
endif
# 설정된 실행 파일 경로를 공백과 달러 기호까지 포함해 문자 그대로 유지한다.
export SALUS_RT_CXX := $(value SALUS_CLANGXX)

# 항상 적용되므로 CXXFLAGS를 재정의해도 언어 수준과 경고가 유지된다.
STD_FLAGS  := -std=c++20 -pthread
WARN_FLAGS := -Wall -Wextra -Wpedantic
FP_FLAGS   := -ffp-contract=off
COMPILER_FRAME_WARN := -Wframe-larger-than=65536
RT_FRAME_WARN       := -Wframe-larger-than=8192
SAN_RT_FRAME_WARN   := -Wframe-larger-than=16384
DEP_FLAGS   = -MMD -MP
REPRO_FLAGS := $(if $(or $(SOURCE_DATE_EPOCH),$(filter 1,$(SALUS_REPRODUCIBLE))),-ffile-prefix-map=$(CURDIR)=. -frandom-seed=salus,)
HOST_OS     := $(shell uname -s)
AR_FLAGS    := $(if $(filter Linux,$(HOST_OS)),rcsD,rcs)
VPATH       := frontend:typeck:mir:codegen:runtime:cli
INC_FLAGS   := -I. -Ifrontend -Itypeck -Imir -Icodegen -Iruntime -Icli

SOURCES := parse.cpp parse_expr.cpp project.cpp modules.cpp format.cpp units.cpp i32.cpp scalar_io.cpp io_reactor.cpp live_io.cpp spatial.cpp ownership.cpp ownership_liveness.cpp replay_fingerprint.cpp schedule_path.cpp schedule_tape.cpp recording.cpp recording_file.cpp cli_recording.cpp cli_dap.cpp cli_test.cpp cli_trace.cpp cli_impact.cpp lsp_protocol.cpp lsp_index.cpp lsp_handlers.cpp cli_pkg.cpp cli_report.cpp cli_sbom.cpp cli_evidence.cpp git_history.cpp scheduler.cpp cpu_job_pool.cpp engine_types.cpp engine_interpreter.cpp engine_checker_decls.cpp engine_checker_generics.cpp engine_checker_concepts.cpp engine_checker_safety.cpp engine_checker_expr.cpp engine_checker_match.cpp engine_checker_calls.cpp engine_checker_builtins.cpp engine.cpp repl.cpp navigation.cpp mir_lower.cpp mir_lower_expr.cpp mir_precision.cpp mir_vm.cpp mir_vm_ops.cpp mir_repl.cpp mir_verify.cpp mir_breakpoints.cpp reload_interface.cpp mir_reload.cpp mir_debug.cpp mir_llvm_support.cpp mir_llvm_layout.cpp mir_llvm_expr.cpp mir_llvm_coro.cpp mir_llvm_ffi.cpp mir_llvm.cpp native_build.cpp native_text.cpp native_arrays.cpp native_object.cpp main.cpp
OBJECTS := $(addprefix $(BUILD_DIR)/,$(SOURCES:.cpp=.o)) $(BUILD_DIR)/monocypher.o
# 빌드한 실행 파일이 --record로 기록을 게시하므로 런타임에도 기록 직렬화·파일(recording*.cpp, native_record.cpp)과
# 인증 암호화(monocypher)가 들어간다. 정적 아카이브라 기록 진입 래퍼나 패닉 경로를 부르는 실행 파일만 링크한다.
RT_SOURCES := native_runtime.cpp native_live_io.cpp native_arrays.cpp native_object.cpp native_owned.cpp native_sync.cpp native_observe.cpp native_tasks.cpp native_text.cpp native_record.cpp native_rt_pool.cpp recording.cpp recording_file.cpp replay_fingerprint.cpp schedule_path.cpp schedule_tape.cpp scheduler.cpp cpu_job_pool.cpp task_runtime.cpp scalar_io.cpp io_reactor.cpp live_io.cpp spatial.cpp
RT_OBJS := $(addprefix $(BUILD_DIR)/rt-,$(RT_SOURCES:.cpp=.o)) $(BUILD_DIR)/rt-monocypher.o
SAN_RT_OBJS := $(addprefix $(BUILD_DIR)/san-rt-,$(RT_SOURCES:.cpp=.o)) $(BUILD_DIR)/san-rt-monocypher.o
COV_RT_OBJS := $(addprefix $(BUILD_DIR)/cov-rt-,$(RT_SOURCES:.cpp=.o)) $(BUILD_DIR)/cov-rt-monocypher.o
DEPS    := $(OBJECTS:.o=.d) $(RT_OBJS:.o=.d) $(SAN_RT_OBJS:.o=.d) $(COV_RT_OBJS:.o=.d)
BINARY  := $(BUILD_DIR)/salus
RUNTIME := $(BUILD_DIR)/libsalus_rt.a
SAN_RUNTIME := $(BUILD_DIR)/libsalus_rt_sanitized.a
COV_RUNTIME := $(BUILD_DIR)/libsalus_rt_cov.a
SAN_FLAGS := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
RT_COV_FLAGS ?= -O0 -fprofile-instr-generate -fcoverage-mapping

.PHONY: all test sanitized-runtime coverage-runtime tsan msan target-runtime clean

all: $(BINARY)

tsan:
	$(MAKE) BUILD_DIR="$(BUILD_DIR)-tsan" CXXFLAGS="-O1 -g -fsanitize=thread -fno-omit-frame-pointer" LDFLAGS="-fsanitize=thread" all

msan:
	$(MAKE) BUILD_DIR="$(BUILD_DIR)-msan" CXXFLAGS="-O1 -g -fsanitize=memory -fsanitize-memory-track-origins -fno-omit-frame-pointer" LDFLAGS="-fsanitize=memory" all

quote = $(foreach f,$(1),"$(f)")

# 처리계 실행 파일과 생성될 프로그램의 런타임은 별도 산출물이다. 실행 파일을 쓸 때 바로 네이티브 프로그램도 링크할 수 있도록 둘 다 준비한다.
$(BINARY): $(OBJECTS) | $(RUNTIME)
	$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$@" $(call quote,$(OBJECTS)) $(NATIVE_LOADER_LIBS)

$(BUILD_DIR)/monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h | $(BUILD_DIR)
	$(CC) -std=c99 -O2 $(COMPILER_FRAME_WARN) $(REPRO_FLAGS) $(CPPFLAGS) $(CFLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(FP_FLAGS) $(COMPILER_FRAME_WARN) $(REPRO_FLAGS) $(INC_FLAGS) $(CXXFLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

# 독립 실행형 런타임은 대상 실행 파일에 링크되며, 컴파일러 자체를 빌드하는 데 쓰는
# 플래그(새니타이저 포함)와는 무관하다.
$(BUILD_DIR)/rt-%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(FP_FLAGS) $(RT_FRAME_WARN) $(REPRO_FLAGS) $(INC_FLAGS) -O2 -ffunction-sections -fdata-sections -fPIC -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 $(DEP_FLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/rt-monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h | $(BUILD_DIR)
	$(CC) -std=c99 -O2 $(FP_FLAGS) $(RT_FRAME_WARN) $(REPRO_FLAGS) -ffunction-sections -fdata-sections -fPIC -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -c -o "$@" "$<"

$(RUNTIME): $(RT_OBJS)
ifeq ($(HOST_OS),Darwin)
	/usr/bin/libtool -static -D -o "$@" $(call quote,$(RT_OBJS))
else
	$(AR) $(AR_FLAGS) "$@" $(call quote,$(RT_OBJS))
endif

# 네이티브 테스트가 검사된 런타임을 명시적으로 선택할 수 있도록 일반 아카이브와 다른 이름으로 빌드한다.
sanitized-runtime: $(SAN_RUNTIME)

$(BUILD_DIR)/san-rt-%.o: %.cpp Makefile | $(BUILD_DIR)
	"$${SALUS_RT_CXX:-clang++}" $(STD_FLAGS) $(WARN_FLAGS) $(FP_FLAGS) $(SAN_RT_FRAME_WARN) $(INC_FLAGS) $(SAN_FLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/san-rt-monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h Makefile | $(BUILD_DIR)
	"$${SALUS_RT_CXX:-clang++}" -x c -std=c99 $(FP_FLAGS) $(SAN_RT_FRAME_WARN) $(SAN_FLAGS) -c -o "$@" "$<"

$(SAN_RUNTIME): $(SAN_RT_OBJS)
ifeq ($(HOST_OS),Darwin)
	/usr/bin/libtool -static -D -o "$@" $(call quote,$(SAN_RT_OBJS))
else
	$(AR) $(AR_FLAGS) "$@" $(call quote,$(SAN_RT_OBJS))
endif

# 계측 커버리지 측정을 위한 런타임 아카이브($(BUILD_DIR)/libsalus_rt_cov.a)다.
coverage-runtime: $(COV_RUNTIME)

$(BUILD_DIR)/cov-rt-%.o: %.cpp Makefile | $(BUILD_DIR)
	"$${SALUS_RT_CXX:-$(CXX)}" $(STD_FLAGS) $(WARN_FLAGS) $(FP_FLAGS) $(SAN_RT_FRAME_WARN) $(INC_FLAGS) -fPIC $(RT_COV_FLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/cov-rt-monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h Makefile | $(BUILD_DIR)
	"$${SALUS_RT_CXX:-$(CXX)}" -x c -std=c99 $(FP_FLAGS) $(SAN_RT_FRAME_WARN) -O2 -fPIC -c -o "$@" "$<"

$(COV_RUNTIME): $(COV_RT_OBJS)
ifeq ($(HOST_OS),Darwin)
	/usr/bin/libtool -static -D -o "$@" $(call quote,$(COV_RT_OBJS))
else
	$(AR) $(AR_FLAGS) "$@" $(call quote,$(COV_RT_OBJS))
endif

# 크로스 타깃용 정적 런타임 아카이브($(BUILD_DIR)/lib/$(TARGET_TRIPLE)/libsalus_rt.a)를 빌드한다.
TARGET_TRIPLE ?=
SYSROOT ?=
TARGET_RT_DIR := $(BUILD_DIR)/lib/$(TARGET_TRIPLE)
TARGET_RT_FLAGS := $(if $(TARGET_TRIPLE),--target=$(TARGET_TRIPLE)) $(if $(SYSROOT),--sysroot=$(SYSROOT))
TARGET_RT_OBJS := $(addprefix $(TARGET_RT_DIR)/rt-,$(RT_SOURCES:.cpp=.o)) $(TARGET_RT_DIR)/rt-monocypher.o

target-runtime:
	@if [ -z "$(TARGET_TRIPLE)" ]; then echo "error: TARGET_TRIPLE is required (e.g. TARGET_TRIPLE=aarch64-linux-gnu)" >&2; exit 2; fi
	$(MAKE) "$(TARGET_RT_DIR)/libsalus_rt.a" TARGET_TRIPLE="$(TARGET_TRIPLE)" SYSROOT="$(SYSROOT)" BUILD_DIR="$(BUILD_DIR)"

$(TARGET_RT_DIR):
	mkdir -p "$(TARGET_RT_DIR)"

$(TARGET_RT_DIR)/rt-%.o: %.cpp | $(TARGET_RT_DIR)
	"$${SALUS_RT_CXX:-clang++}" $(TARGET_RT_FLAGS) $(STD_FLAGS) $(WARN_FLAGS) $(FP_FLAGS) $(RT_FRAME_WARN) $(INC_FLAGS) -O2 -ffunction-sections -fdata-sections -c -o "$@" "$<"

$(TARGET_RT_DIR)/rt-monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h | $(TARGET_RT_DIR)
	"$${SALUS_RT_CXX:-clang++}" $(TARGET_RT_FLAGS) -x c -std=c99 $(FP_FLAGS) $(RT_FRAME_WARN) -O2 -ffunction-sections -fdata-sections -c -o "$@" "$<"

$(TARGET_RT_DIR)/libsalus_rt.a: $(TARGET_RT_OBJS)
	$(AR) rcs "$@" $(call quote,$(TARGET_RT_OBJS))

$(BUILD_DIR):
	mkdir -p "$(BUILD_DIR)"

# 프런트엔드 단위 시험은 이 빌드의 목적 파일과 링크한다. 명령줄의 CXXFLAGS는 make가 환경 변수로 넘긴다.
test: all
	python3 ../../tests/prototype/test_cli.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_modules_fmt.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_repl.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_repl_native.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_debug_reload.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_record_interrupted.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_lang_core.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_record_revision.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_record_resume.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_frontend_golden.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_diagnostics_catalog.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_cli_contract.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_phase4_tcb_coverage.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_examples.py "$(abspath $(BINARY))"
	python3 ../../tests/prototype/test_examples_e2e.py "$(abspath $(BINARY))"
	python3 ../../tests/unit/test_frontend.py "$(abspath $(BINARY))"
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_generic_enums_and_impls.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_local_and_disjoint_borrows.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_lang_core_completeness.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_lang_ergonomics_and_combinators.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_combinators_and_assoc_types.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_nll_and_cross_feature.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_ref_returns_and_concept_check.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_three_engine_fuzz.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_stdlib_core_modules.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_stdlib_medical_modules.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_opus55_compiler_soundness.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_opus55_stdlib_pure.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_opus55_runtime_systems.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_array_assign_and_float_range.py
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_integer_unit_convert.py
	$(BINARY) test --engines=both ../../tests/ui/declarative
	$(BINARY) test --engines=both ../../tests/run/declarative
	SALUS_BIN="$(abspath $(BINARY))" python3 -IB ../../tests/prototype/test_declarative_sal_runner.py

# 이 Makefile이 만드는 파일만 제거한다. BUILD_DIR 자체는 그 결과 비어 있을 때만
# 제거한다. 재귀적으로 삭제하지 않는다.
clean:
	rm -f -- $(call quote,$(BINARY) $(RUNTIME) $(SAN_RUNTIME) $(COV_RUNTIME) $(OBJECTS) $(RT_OBJS) $(SAN_RT_OBJS) $(COV_RT_OBJS) $(DEPS))
	-rmdir -- "$(BUILD_DIR)" 2>/dev/null || true

-include $(DEPS)
