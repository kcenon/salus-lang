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
STD_FLAGS  := -std=c++20
WARN_FLAGS := -Wall -Wextra -Wpedantic
DEP_FLAGS   = -MMD -MP

SOURCES := parse.cpp units.cpp i32.cpp ownership.cpp scheduler.cpp engine.cpp main.cpp
OBJECTS := $(addprefix $(BUILD_DIR)/,$(SOURCES:.cpp=.o))
DEPS    := $(OBJECTS:.o=.d)
BINARY  := $(BUILD_DIR)/salus

.PHONY: all test clean

all: $(BINARY)

quote = $(foreach f,$(1),"$(f)")

$(BINARY): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o "$@" $(call quote,$(OBJECTS))

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
	$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) $(DEP_FLAGS) -c -o "$@" "$<"

$(BUILD_DIR):
	mkdir -p "$(BUILD_DIR)"

test: $(BINARY)
	python3 ../../tests/prototype/test_cli.py "$(abspath $(BINARY))"

# Removes only the files this Makefile creates; BUILD_DIR itself is removed
# only if that leaves it empty. Never deletes recursively.
clean:
	rm -f -- $(call quote,$(BINARY) $(OBJECTS) $(DEPS))
	-rmdir -- "$(BUILD_DIR)" 2>/dev/null || true

-include $(DEPS)
