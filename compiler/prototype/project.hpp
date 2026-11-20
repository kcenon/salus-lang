#pragma once

// Each contextual directive appears at most once:
//   ('entry' | 'checks' | 'requirements') quoted-path ';'

#include "syntax.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace salus::project {

struct Manifest {
    std::string entry;
    std::string checks;
    std::optional<std::string> requirements;
};

struct LoadError {
    std::string file;
    Diagnostic diagnostic;
    int status;
};

// Parse an editor buffer without resolving paths.
Manifest parse(std::string_view source);

// Anchor relative paths at the manifest's directory. Throws LoadError on failure.
Manifest load(const std::string& path);

bool is_manifest(const std::string& path);

} // namespace salus::project
