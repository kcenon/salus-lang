# Salus compiler build. Portable to GNU Make 3.81 (macOS) and newer.
#
#   make                         build $(BUILD_DIR)/salus
#   make test                    run the CLI prototype tests
#   make BUILD_DIR=build-asan CXXFLAGS="-O1 -g -fsanitize=address,undefined"
#   make clean

BUILD_DIR ?= build
CXXFLAGS  ?= -O2 -g
LDFLAGS   ?=

# Always applied, so overriding CXXFLAGS keeps the language level and warnings.
STD_FLAGS  := -std=c++20 -pthread
WARN_FLAGS := -Wall -Wextra -Wpedantic
DEP_FLAGS   = -MMD -MP

SOURCES := parse.cpp units.cpp i32.cpp scalar_io.cpp ownership.cpp scheduler.cpp task_runtime.cpp engine.cpp mir_lower.cpp mir_vm.cpp mir_llvm.cpp native_build.cpp main.cpp
OBJECTS := $(addprefix $(BUILD_DIR)/,$(SOURCES:.cpp=.o))
RT_OBJS := $(addprefix $(BUILD_DIR)/rt-,native_runtime.o native_arrays.o native_owned.o native_observe.o native_tasks.o scheduler.o task_runtime.o scalar_io.o)
DEPS    := $(OBJECTS:.o=.d) $(RT_OBJS:.o=.d)
BINARY  := $(BUILD_DIR)/salus
RUNTIME := $(BUILD_DIR)/libsalus_rt.a

.PHONY: all test clean

all: $(BINARY)

quote = $(foreach f,$(1),"$(f)")

$(BINARY): $(OBJECTS) | $(RUNTIME)
	$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$@" $(call quote,$(OBJECTS))

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

# The standalone runtime is linked into target executables, independently of
# the flags (including sanitizers) used to build the compiler itself.
$(BUILD_DIR)/rt-%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) -O2 $(DEP_FLAGS) -c -o "$@" "$<"

$(RUNTIME): $(RT_OBJS)
	$(AR) rcs "$@" $(call quote,$(RT_OBJS))

$(BUILD_DIR):
	mkdir -p "$(BUILD_DIR)"

test: all
	python3 ../../tests/prototype/test_cli.py "$(abspath $(BINARY))"

# Removes only the files this Makefile creates; BUILD_DIR itself is removed
# only if that leaves it empty. Never deletes recursively.
clean:
	rm -f -- $(call quote,$(BINARY) $(RUNTIME) $(OBJECTS) $(RT_OBJS) $(DEPS))
	-rmdir -- "$(BUILD_DIR)" 2>/dev/null || true

-include $(DEPS)
