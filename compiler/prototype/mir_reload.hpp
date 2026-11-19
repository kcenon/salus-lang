#pragma once

#include "editor_text.hpp"
#include "mir_breakpoints.hpp"

#include <map>
#include <memory>
#include <set>

namespace salus::mir {

struct CodeRevision {
    CodeRevision(const Module& code, std::unique_ptr<Module> owned, unsigned id,
                 const Program& program, std::string_view source);

    std::unique_ptr<Module> owned; // First revision borrows the driver's module.
    const Module& code;
    unsigned id;
    std::map<std::string, Index> functions;
    std::set<std::string> asynchronous;
    std::string hash;
    editor::EditorColumns columns;
    BreakpointRules rules;
};

struct ReloadResult {
    std::string status; // Fixed protocol code; never source text.
    Position error{};
    std::string diagnostic;
};

// Only a cooperative debugger safe point can publish a new revision. Frames and
// owned aggregates retain their original module's interpretation of all MIR indices.
class LiveCode {
public:
    LiveCode(const Module& initial, const std::string& path, std::string_view source, bool locked,
             std::vector<ReloadPoint>* log);
    CodeRevision& current() const { return *current_; }
    std::shared_ptr<const CodeRevision> image() const { return current_; }
    std::shared_ptr<const CodeRevision> revision(unsigned id) const { return versions_.at(id).lock(); }
    bool locked() const { return locked_; }

    std::shared_ptr<int> retain_async(const std::string& name);
    ReloadResult reload(std::string_view expected_hash, const DebugSite* site);
private:
    std::string path_;
    Program declarations_;
    std::shared_ptr<CodeRevision> current_;
    std::map<unsigned, std::weak_ptr<CodeRevision>> versions_;
    std::map<std::string, std::weak_ptr<int>> active_;
    bool locked_;
    std::vector<ReloadPoint>* log_;
};

const char* reload_message(std::string_view status);

} // namespace salus::mir
