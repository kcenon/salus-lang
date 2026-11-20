#include "git_history.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace salus::history {
namespace {
namespace fs = std::filesystem;

#ifndef _WIN32
struct Descriptor {
    int fd;
    ~Descriptor() { if (fd >= 0) close(fd); }
};
struct Actions {
    posix_spawn_file_actions_t value;
    Actions() {
        if (posix_spawn_file_actions_init(&value)) throw std::runtime_error("cannot initialize Git process");
    }
    ~Actions() { posix_spawn_file_actions_destroy(&value); }
};
#endif

std::string query(const fs::path& cwd, const std::vector<std::string>& args, const char* failure) {
#ifdef _WIN32
    (void)cwd; (void)args; (void)failure;
    throw std::runtime_error("Git impact analysis requires a POSIX host");
#else
    // 비공개 익명 파일은 파이프 길이와 무관하게 이진 출력을 허용한다. 자식을 설정하기 전에
    // 그 디스크립터를 표준 스트림에서 다른 번호로 옮긴다.
    std::FILE* temp = std::tmpfile();
    if (!temp) throw std::runtime_error("cannot capture Git output");
    Descriptor out{fcntl(fileno(temp), F_DUPFD_CLOEXEC, 3)};
    std::fclose(temp);
    if (out.fd < 0) throw std::runtime_error("cannot capture Git output");
    Actions actions;
    if (posix_spawn_file_actions_adddup2(&actions.value, out.fd, STDOUT_FILENO) ||
        posix_spawn_file_actions_addopen(&actions.value, STDIN_FILENO, "/dev/null", O_RDONLY, 0) ||
        posix_spawn_file_actions_addopen(&actions.value, STDERR_FILENO, "/dev/null", O_WRONLY, 0))
        throw std::runtime_error("cannot configure Git process");
    std::vector<std::string> words{"git", "--no-pager", "--no-replace-objects", "--literal-pathspecs", "-C", cwd.string()};
    words.insert(words.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, "git", &actions.value, nullptr, argv.data(), environ))
        throw std::runtime_error("cannot start Git from PATH");
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::runtime_error("cannot wait for Git");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) throw std::runtime_error(failure);
    std::string result;
    char buffer[16384];
    for (off_t offset = 0;;) {
        const auto n = pread(out.fd, buffer, sizeof buffer, offset);
        if (n == 0) return result;
        if (n > 0) { result.append(buffer, static_cast<std::size_t>(n)); offset += n; }
        else if (errno != EINTR) throw std::runtime_error("cannot read Git output");
    }
#endif
}

bool is_oid(std::string_view name) {
    return (name.size() == 40 || name.size() == 64) && std::ranges::all_of(name, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::string commit(const fs::path& root, const std::string& ref) {
    if (ref.starts_with('-')) throw std::runtime_error("expected a Git revision");
    auto oid = query(root, {"rev-parse", "--verify", "--end-of-options", ref + "^{commit}"}, "cannot resolve the Git revision");
    if (oid.ends_with('\n')) oid.pop_back();
    if (!is_oid(oid)) throw std::runtime_error("expected exactly one Git commit");
    return oid;
}

// 두 판을 먼저 확정해 후속 트리 조회가 같은 커밋을 사용하게 한다. 비교 범위가 모호한 입력은 이 경계에서 처리한다.
void resolve_range(Comparison& repo, const std::string& range) {
    const auto dots = range.find("..");
    if (dots == range.npos) {
        repo.head = commit(repo.root, range);
        // 실제 부모 헤더를 읽는다. 누락된 얕은 부모는 오류이고,
        // 진짜 루트 커밋은 빈 트리와 비교한다.
        const auto raw = query(repo.root, {"cat-file", "commit", repo.head}, "cannot read the selected commit");
        const auto header = std::string_view(raw).substr(0, raw.find("\n\n"));
        const auto at = header.find("\nparent ");
        if (at != header.npos) {
            const auto line = header.substr(at + 8);
            repo.base = commit(repo.root, std::string(line.substr(0, line.find('\n'))));
        }
        return;
    }
    const bool merge = range.compare(dots, 3, "...") == 0;
    const auto left = range.substr(0, dots), right = range.substr(dots + (merge ? 3 : 2));
    repo.base = commit(repo.root, left.empty() ? "HEAD" : left);
    repo.head = commit(repo.root, right.empty() ? "HEAD" : right);
    if (merge) {
        auto base = query(repo.root, {"merge-base", "--all", repo.base, repo.head}, "cannot find a common Git ancestor");
        if (base.ends_with('\n')) base.pop_back();
        if (!is_oid(base)) throw std::runtime_error("ambiguous merge base, select an explicit BASE..TIP");
        repo.base = std::move(base);
    }
}

std::string_view next_record(std::string_view& data) {
    const auto nul = data.find('\0');
    if (nul == data.npos) throw std::runtime_error("incomplete Git tree record");
    const auto record = data.substr(0, nul);
    data.remove_prefix(nul + 1);
    return record;
}

// Git이 내놓은 경로와 객체 ID를 읽어 각 판의 소스를 찾는다. 파일 이름에 공백이나 개행이 있어도 레코드 경계를 보존한다.
Paths tree(const fs::path& root, const std::string& oid, const fs::path& scope) {
    Paths result;
    if (oid.empty()) return result;
    std::vector<std::string> args{"ls-tree", "-r", "-z", "--full-tree", oid, "--"};
    if (scope != ".") args.push_back(scope.generic_string());
    const auto bytes = query(root, args, "cannot read the selected Git tree");
    std::string_view data(bytes);
    while (!data.empty()) {
        const auto record = next_record(data);
        if (!(record.starts_with("100644 blob ") || record.starts_with("100755 blob "))) continue;
        const auto tab = record.find('\t');
        if (tab == record.npos || !is_oid(record.substr(12, tab - 12))) throw std::runtime_error("invalid Git blob record");
        const fs::path path(record.substr(tab + 1));
        if (path.extension() != ".sal") continue;
        const auto subdir = path.lexically_relative(scope).parent_path();
        if (std::ranges::any_of(subdir, [](const auto& dir) {
            return dir.string().starts_with('.') || dir == "node_modules";
        })) continue;
        result.emplace(path.generic_string(), record.substr(12, tab - 12));
    }
    return result;
}
} // namespace

Comparison compare(const fs::path& target, const std::string& range) {
    Comparison repo;
    auto path = fs::absolute(target).lexically_normal();
    if (path.has_relative_path() && path.filename().empty()) path = path.parent_path();
    auto dir = path;
    while (!fs::is_directory(dir) || fs::is_symlink(dir)) {
        if (dir == dir.root_path()) throw std::runtime_error("cannot locate the Git worktree");
        dir = dir.parent_path();
    }
    auto root = query(dir, {"rev-parse", "--show-toplevel"}, "the selected path must be in a Git worktree");
    if (root.ends_with('\n')) root.pop_back();
    repo.root = fs::canonical(root);
    auto scope = (fs::canonical(dir) / path.lexically_relative(dir)).lexically_normal().lexically_relative(repo.root);
    if (scope.empty() || *scope.begin() == "..") throw std::runtime_error("selected path is outside the Git worktree");
    if (scope != "." && scope.filename().empty()) scope = scope.parent_path();
    resolve_range(repo, range);
    repo.before = tree(repo.root, repo.base, scope);
    repo.after = repo.base == repo.head ? repo.before : tree(repo.root, repo.head, scope);
    if (repo.before.empty() && repo.after.empty()) throw std::runtime_error("no tracked Salus source in the selected path at either revision");
    if (repo.base.empty() || repo.before == repo.after) return repo;
    const auto bytes = query(repo.root, {"diff-tree", "-r", "--no-ext-diff", "--no-textconv", "--no-commit-id", "-M",
        "--diff-filter=R", "--name-status", "-z", repo.base, repo.head, "--"}, "cannot compare Git tree paths");
    std::string_view data(bytes);
    while (!data.empty()) {
        if (!next_record(data).starts_with('R')) throw std::runtime_error("invalid Git rename record");
        const std::string before(next_record(data)), after(next_record(data));
        if (repo.before.contains(before) && repo.after.contains(after)) repo.renames.emplace(before, after);
    }
    return repo;
}

std::string read_blob(const fs::path& root, const std::string& oid) {
    return query(root, {"cat-file", "blob", oid}, "cannot read a tracked Salus blob");
}

} // namespace salus::history
