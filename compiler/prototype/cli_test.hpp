#pragma once
#include <string>

namespace salus::cli {
int test_command(int argc, char** argv);
int project_tests(const std::string& target, const char* driver);
}
