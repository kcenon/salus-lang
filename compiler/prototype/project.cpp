#include "project.hpp"

#include "cli_file.hpp"

#include <filesystem>
#include <system_error>

namespace salus::project {
namespace {

std::string anchored(const std::filesystem::path& base, const std::string& text) {
    return (base / text).lexically_normal().string();
}

} // namespace

// 편집기의 선언 문법 검사와 달리 실제 파일에서 읽은 상대 경로는 프로젝트 디렉터리를 기준으로 고정한다. 호출자의 작업 디렉터리에 의존하지 않는다.
Manifest load(const std::string& path) {
    const std::optional<std::string> source = cli::read_file(path);
    if (!source) throw LoadError{path, {{}, "E_PROJECT_IO", "cannot read the project manifest"}, 2};
    return load(path, *source);
}

Manifest load(const std::string& path, std::string_view source) {
    Manifest manifest;
    try {
        manifest = parse(source);
    } catch (const Diagnostic& d) {
        throw LoadError{path, d, 1};
    }

    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) throw LoadError{path, {{}, "E_PROJECT_IO", "cannot resolve the manifest directory: " + ec.message()}, 2};
    const std::filesystem::path base = absolute.parent_path();

    manifest.entry = anchored(base, manifest.entry);
    manifest.checks = anchored(base, manifest.checks);
    if (manifest.requirements) manifest.requirements = anchored(base, *manifest.requirements);
    return manifest;
}

bool is_manifest(const std::string& path) {
    return std::filesystem::path(path).extension().string() == ".salproj";
}

std::string module_root(const Manifest& manifest) {
    return std::filesystem::path(manifest.entry).parent_path().string();
}

} // namespace salus::project
