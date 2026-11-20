# Salus compiler build. Portable to GNU Make 3.81 (macOS) and newer.
#
#   make                         build $(BUILD_DIR)/salus
#   make test                    run the CLI prototype tests
#   make sanitized-runtime       build the runtime for salus build --sanitize-native
#   make BUILD_DIR=build-asan CXXFLAGS="-O1 -g -fsanitize=address,undefined"
#   make clean

BUILD_DIR ?= build
CXXFLAGS  ?= -O2 -g
LDFLAGS   ?=
# Keep the configured executable path literal, including spaces and dollar signs.
export SALUS_RT_CXX := $(value SALUS_CLANGXX)

# Always applied, so overriding CXXFLAGS keeps the language level and warnings.
STD_FLAGS  := -std=c++20 -pthread
WARN_FLAGS := -Wall -Wextra -Wpedantic
DEP_FLAGS   = -MMD -MP

SOURCES := parse.cpp project.cpp format.cpp units.cpp i32.cpp scalar_io.cpp spatial.cpp ownership.cpp replay_fingerprint.cpp schedule_path.cpp schedule_tape.cpp recording.cpp recording_file.cpp cli_recording.cpp cli_test.cpp cli_trace.cpp cli_impact.cpp git_history.cpp scheduler.cpp cpu_job_pool.cpp task_runtime.cpp engine.cpp repl.cpp navigation.cpp mir_lower.cpp mir_vm.cpp mir_breakpoints.cpp reload_interface.cpp mir_reload.cpp mir_debug.cpp mir_llvm.cpp native_build.cpp main.cpp
OBJECTS := $(addprefix $(BUILD_DIR)/,$(SOURCES:.cpp=.o)) $(BUILD_DIR)/monocypher.o
RT_SOURCES := native_runtime.cpp native_arrays.cpp native_owned.cpp native_observe.cpp native_tasks.cpp native_text.cpp replay_fingerprint.cpp schedule_path.cpp schedule_tape.cpp scheduler.cpp cpu_job_pool.cpp task_runtime.cpp scalar_io.cpp spatial.cpp
RT_OBJS := $(addprefix $(BUILD_DIR)/rt-,$(RT_SOURCES:.cpp=.o))
SAN_RT_OBJS := $(addprefix $(BUILD_DIR)/san-rt-,$(RT_SOURCES:.cpp=.o))
DEPS    := $(OBJECTS:.o=.d) $(RT_OBJS:.o=.d) $(SAN_RT_OBJS:.o=.d)
BINARY  := $(BUILD_DIR)/salus
RUNTIME := $(BUILD_DIR)/libsalus_rt.a
SAN_RUNTIME := $(BUILD_DIR)/libsalus_rt_sanitized.a
SAN_FLAGS := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

.PHONY: all test sanitized-runtime clean

all: $(BINARY)

quote = $(foreach f,$(1),"$(f)")

$(BINARY): $(OBJECTS) | $(RUNTIME)
	$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$@" $(call quote,$(OBJECTS))

$(BUILD_DIR)/monocypher.o: third_party/monocypher/monocypher.c third_party/monocypher/monocypher.h | $(BUILD_DIR)
	$(CC) -std=c99 -O2 $(CPPFLAGS) $(CFLAGS) -c -o "$@" "$<"

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

# The standalone runtime is linked into target executables, independently of
# the flags (including sanitizers) used to build the compiler itself.
$(BUILD_DIR)/rt-%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) -O2 $(DEP_FLAGS) -c -o "$@" "$<"

$(RUNTIME): $(RT_OBJS)
	$(AR) rcs "$@" $(call quote,$(RT_OBJS))

sanitized-runtime: $(SAN_RUNTIME)

$(BUILD_DIR)/san-rt-%.o: %.cpp Makefile | $(BUILD_DIR)
	"$${SALUS_RT_CXX:-clang++}" $(STD_FLAGS) $(WARN_FLAGS) $(SAN_FLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

$(SAN_RUNTIME): $(SAN_RT_OBJS)
	$(AR) rcs "$@" $(call quote,$(SAN_RT_OBJS))

$(BUILD_DIR):
	mkdir -p "$(BUILD_DIR)"

test: all
	python3 ../../tests/prototype/test_cli.py "$(abspath $(BINARY))"

# Removes only the files this Makefile creates; BUILD_DIR itself is removed
# only if that leaves it empty. Never deletes recursively.
clean:
	rm -f -- $(call quote,$(BINARY) $(RUNTIME) $(SAN_RUNTIME) $(OBJECTS) $(RT_OBJS) $(SAN_RT_OBJS) $(DEPS))
	-rmdir -- "$(BUILD_DIR)" 2>/dev/null || true

-include $(DEPS)
