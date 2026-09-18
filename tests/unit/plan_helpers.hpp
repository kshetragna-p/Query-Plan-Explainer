#pragma once
#include <memory>
#include <string>
#include <vector>

#include "algebra/relational_expr.hpp"
#include "binder/binder.hpp"
#include "plan/plan_printer.hpp"
#include "plan/planner.hpp"
#include "sql/lexer.hpp"
#include "sql/parser.hpp"

namespace qpe::test {

/// Everything produced by running a query through the Milestone 3 pipeline.
struct PipelineResult {
    SelectStatementPtr stmt;
    BoundQueryPtr      bound;
    RelationalExprPtr  algebra;
    LogicalPlanPtr     plan;
    Diagnostics        errors;

    bool ok() const { return plan != nullptr && errors.empty(); }
    /// First error message, or "" — keeps failure output readable.
    std::string firstError() const { return errors.empty() ? "" : errors[0].message; }
    const PlanNode& root() const { return plan->root(); }
};

/// Run SQL through lex -> parse -> bind -> plan against the sample catalog.
inline PipelineResult runPipeline(const std::string& sql,
                                  const Catalog* catalog = nullptr) {
    static const Catalog defaultCatalog = Catalog::sampleCatalog();
    const Catalog& cat = catalog ? *catalog : defaultCatalog;

    PipelineResult out;

    Lexer lexer(sql);
    auto tokens = lexer.tokenize();
    for (const auto& d : lexer.errors()) out.errors.push_back(d);

    Parser parser(tokens, sql);
    auto parsed = parser.parseStatement();
    for (const auto& d : parsed.errors()) out.errors.push_back(d);
    if (!parsed.hasValue()) return out;
    out.stmt = const_cast<Result<SelectStatementPtr>&>(parsed).release();
    if (!out.errors.empty()) return out;

    Binder binder(cat, sql);
    auto bound = binder.bind(*out.stmt);
    for (const auto& d : bound.errors()) out.errors.push_back(d);
    if (!bound.ok()) return out;
    out.bound = const_cast<Result<BoundQueryPtr>&>(bound).release();

    Planner planner;
    out.algebra = planner.buildRelationalAlgebra(*out.bound);
    out.plan    = planner.buildLogicalPlan(*out.bound);
    return out;
}

/// Navigate to a node by following child index 0 `depth` times.
/// `child(root, 0)` is the root itself.
inline const PlanNode* childAt(const PlanNode& root, int depth) {
    const PlanNode* n = &root;
    for (int i = 0; i < depth; ++i) {
        if (n->children.empty()) return nullptr;
        n = n->children[0].get();
    }
    return n;
}

/// The chain of operator types from the root down the leftmost spine.
/// Structural assertion helper: compare against an expected vector rather than
/// matching printed strings, so tests survive label changes.
inline std::vector<LogicalOperatorType> spine(const PlanNode& root) {
    std::vector<LogicalOperatorType> out;
    const PlanNode* n = &root;
    while (n != nullptr) {
        out.push_back(n->op);
        n = n->children.empty() ? nullptr : n->children[0].get();
    }
    return out;
}

/// Does any error message contain this fragment?
inline bool hasError(const PipelineResult& r, const std::string& fragment) {
    for (const auto& d : r.errors) {
        if (d.message.find(fragment) != std::string::npos) return true;
    }
    return false;
}

inline bool hasHint(const PipelineResult& r, const std::string& fragment) {
    for (const auto& d : r.errors) {
        if (d.hint.find(fragment) != std::string::npos) return true;
    }
    return false;
}

}  // namespace qpe::test
