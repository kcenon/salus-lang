#pragma once

#include "ownership.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace salus::ownership_detail {

class CfgLiveness {
public:
    void build(const Function& fn, std::span<const Statement> body,
               const std::function<MoveFacts(const Expr&)>& facts,
               const MoveQueries& queries);
    bool active() const { return active_; }
    int var_of(const void* decl) const;
    int node_of(const Statement& s) const;
    int node_of(const Expr& e) const;
    bool is_live_in(int node, int var) const;
    bool is_live_out(int node, int var) const;

private:
    struct Node {
        std::vector<int> succ;
        std::vector<int> use;
        std::vector<int> def;
    };

    struct LoopTarget {
        int head;
        int exit;
        bool broke = false;
    };

    bool active_ = false;
    int next_var_ = 0;
    std::vector<Node> nodes_;
    std::unordered_map<const void*, int> decl_var_;
    std::unordered_map<const Statement*, int> stmt_node_;
    std::unordered_map<const Expr*, int> expr_node_;
    std::unordered_map<int, std::vector<int>> closure_captures_;
    std::vector<std::unordered_map<std::string, int>> env_;
    std::vector<LoopTarget> loops_;
    std::vector<std::vector<std::uint64_t>> live_in_;
    std::vector<std::vector<std::uint64_t>> live_out_;

    int new_node();
    void add_edge(int from, int to);
    int declare_var(const void* key, const std::string& name);
    int lookup_var(const std::string& name) const;
    void mark_use(int node, int var);
    void mark_def(int node, int var);
    void declare_pattern_vars(const Pattern& pattern, int node, const MoveQueries& queries);
    void collect_pattern_local_names(const Pattern& pattern, std::unordered_set<std::string>& locals) const;
    void collect_closure_free_vars(const Expr& closure, const std::function<MoveFacts(const Expr&)>& facts,
                                   std::vector<int>& out) const;
    int build_block(std::span<const Statement> body, int cur,
                    const std::function<MoveFacts(const Expr&)>& facts,
                    const MoveQueries& queries);
    int build_statement(const Statement& s, int cur,
                        const std::function<MoveFacts(const Expr&)>& facts,
                        const MoveQueries& queries);
    int build_expr(const Expr& e, int cur,
                   const std::function<MoveFacts(const Expr&)>& facts,
                   const MoveQueries& queries,
                   std::vector<int>* let_closure_caps = nullptr);
    static bool has_bit(const std::vector<std::vector<std::uint64_t>>& bits, int node, int var);
    void solve();
};

} // namespace salus::ownership_detail
