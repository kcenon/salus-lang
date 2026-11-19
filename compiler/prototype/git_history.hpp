#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace salus::history {

using Paths = std::map<std::string, std::string>; // Repository-relative path -> Git object ID.
struct Comparison {
    std::filesystem::path root;
    std::string base, head; // An initial commit has an empty base.
    Paths before, after;
    std::map<std::string, std::string> renames;
};

Comparison compare(const std::filesystem::path& target, const std::string& range);
std::string read_blob(const std::filesystem::path& root, const std::string& oid);

} // namespace salus::history
