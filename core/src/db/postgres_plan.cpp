#include "postgres_plan.hpp"

#include <cmath>
#include <functional>
#include <iomanip>
#include <sstream>

#include "../json/json_value.hpp"

namespace qpe {

namespace {

std::string num(std::optional<double> v, int precision = 2) {
    if (!v.has_value()) return "?";
    std::ostringstream s;
    if (*v == std::floor(*v) && std::abs(*v) < 1e15) {
        s << static_cast<long long>(*v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(precision);
        s << *v;
    }
    return s.str();
}

Diagnostic explainError(const std::string& message, const std::string& hint = {}) {
    Diagnostic d;
    d.stage   = DiagnosticStage::Statistics;   // the "external data" stage
    d.message = message;
    d.hint    = hint;
    return d;
}

std::optional<double> numberOf(const JsonValue& obj, const char* key) {
    return obj.numberMember(key);
}

std::string stringOf(const JsonValue& obj, const char* key) {
    if (const auto s = obj.stringMember(key)) return *s;
    return {};
}

std::optional<int> intOf(const JsonValue& obj, const char* key) {
    if (const auto n = obj.numberMember(key)) return static_cast<int>(*n);
    return std::nullopt;
}

void readStringArray(const JsonValue& obj, const char* key, std::vector<std::string>& out) {
    const JsonValue* m = obj.member(key);
    if (!m || !m->isArray()) return;
    for (const auto& item : m->arrayItems) {
        if (item->isString()) out.push_back(item->stringValue);
    }
}

PostgresPlanNodePtr readNode(const JsonValue& obj, int depth) {
    // A plan is a tree the server built; it is not adversarial, but it is external,
    // and a runaway depth would still be our bug to avoid.
    if (depth > 200) return nullptr;

    auto n = std::make_unique<PostgresPlanNode>();
    n->nodeType           = stringOf(obj, "Node Type");
    n->parentRelationship = stringOf(obj, "Parent Relationship");
    n->joinType           = stringOf(obj, "Join Type");
    n->strategy           = stringOf(obj, "Strategy");
    n->relationName       = stringOf(obj, "Relation Name");
    n->alias              = stringOf(obj, "Alias");
    n->indexName          = stringOf(obj, "Index Name");
    n->filter             = stringOf(obj, "Filter");
    n->joinFilter         = stringOf(obj, "Join Filter");
    n->hashCondition      = stringOf(obj, "Hash Cond");
    n->indexCondition     = stringOf(obj, "Index Cond");
    n->recheckCondition   = stringOf(obj, "Recheck Cond");

    n->startupCost = numberOf(obj, "Startup Cost");
    n->totalCost   = numberOf(obj, "Total Cost");
    n->planRows    = numberOf(obj, "Plan Rows");
    n->planWidth   = numberOf(obj, "Plan Width");

    n->actualStartupTimeMs = numberOf(obj, "Actual Startup Time");
    n->actualTotalTimeMs   = numberOf(obj, "Actual Total Time");
    n->actualRows          = numberOf(obj, "Actual Rows");
    n->actualLoops         = numberOf(obj, "Actual Loops");

    n->workersPlanned  = intOf(obj, "Workers Planned");
    n->workersLaunched = intOf(obj, "Workers Launched");
    if (const auto b = obj.boolMember("Parallel Aware")) n->parallelAware = *b;

    n->sharedHitBlocks  = numberOf(obj, "Shared Hit Blocks");
    n->sharedReadBlocks = numberOf(obj, "Shared Read Blocks");

    readStringArray(obj, "Sort Key", n->sortKeys);
    readStringArray(obj, "Group Key", n->groupKeys);

    if (const JsonValue* plans = obj.member("Plans"); plans && plans->isArray()) {
        for (const auto& child : plans->arrayItems) {
            if (!child->isObject()) continue;
            if (PostgresPlanNodePtr c = readNode(*child, depth + 1)) {
                n->children.push_back(std::move(c));
            }
        }
    }
    return n;
}

void renderNode(std::ostringstream& s, const PostgresPlanNode& node, const std::string& prefix,
                bool isLast, bool isRoot, bool withEstimates, bool withActuals) {
    std::ostringstream line;
    line << node.label();

    if (withEstimates && (node.planRows || node.totalCost)) {
        line << "  (pg rows=" << num(node.planRows) << " pg cost=" << num(node.totalCost) << ")";
    }
    if (withActuals && node.actualRows.has_value()) {
        line << "  [actual rows=" << num(node.actualRows);
        if (node.actualLoops.has_value() && *node.actualLoops != 1.0) {
            line << " x" << num(node.actualLoops) << " loops = " << num(node.totalActualRows());
        }
        if (node.actualTotalTimeMs.has_value()) {
            line << " time=" << num(node.actualTotalTimeMs, 3) << "ms";
        }
        line << "]";
    }

    if (isRoot) {
        s << line.str() << "\n";
    } else {
        s << prefix << (isLast ? "└── " : "├── ") << line.str() << "\n";
    }

    const std::string childPrefix = isRoot ? "" : prefix + (isLast ? "    " : "│   ");
    for (size_t i = 0; i < node.children.size(); ++i) {
        renderNode(s, *node.children[i], childPrefix, i + 1 == node.children.size(), false,
                   withEstimates, withActuals);
    }
}

}  // namespace

std::optional<double> PostgresPlanNode::totalActualRows() const {
    if (!actualRows.has_value()) return std::nullopt;
    // PostgreSQL reports rows PER LOOP. Total produced is rows x loops.
    const double loops = actualLoops.value_or(1.0);
    return *actualRows * loops;
}

std::string PostgresPlanNode::label() const {
    std::ostringstream s;
    s << (nodeType.empty() ? "(unknown node)" : nodeType);
    if (!joinType.empty() && joinType != "Inner") s << " [" << joinType << "]";
    if (!strategy.empty() && strategy != "Plain") s << " [" << strategy << "]";
    if (!relationName.empty()) {
        s << " on " << relationName;
        if (!alias.empty() && alias != relationName) s << " " << alias;
    }
    if (!indexName.empty()) s << " using " << indexName;
    return s.str();
}

PostgresPlanNodePtr PostgresPlanNode::clone() const {
    auto n = std::make_unique<PostgresPlanNode>();
    *n = PostgresPlanNode{};
    n->nodeType            = nodeType;
    n->parentRelationship  = parentRelationship;
    n->joinType            = joinType;
    n->strategy            = strategy;
    n->relationName        = relationName;
    n->alias               = alias;
    n->indexName           = indexName;
    n->filter              = filter;
    n->joinFilter          = joinFilter;
    n->hashCondition       = hashCondition;
    n->indexCondition      = indexCondition;
    n->recheckCondition    = recheckCondition;
    n->startupCost         = startupCost;
    n->totalCost           = totalCost;
    n->planRows            = planRows;
    n->planWidth           = planWidth;
    n->actualStartupTimeMs = actualStartupTimeMs;
    n->actualTotalTimeMs   = actualTotalTimeMs;
    n->actualRows          = actualRows;
    n->actualLoops         = actualLoops;
    n->workersPlanned      = workersPlanned;
    n->workersLaunched     = workersLaunched;
    n->parallelAware       = parallelAware;
    n->sortKeys            = sortKeys;
    n->groupKeys           = groupKeys;
    n->sharedHitBlocks     = sharedHitBlocks;
    n->sharedReadBlocks    = sharedReadBlocks;
    for (const auto& c : children) n->children.push_back(c->clone());
    return n;
}

size_t PostgresPlan::nodeCount() const {
    if (!root) return 0;
    size_t                                          count = 0;
    std::function<void(const PostgresPlanNode&)>    walk  = [&](const PostgresPlanNode& n) {
        count++;
        for (const auto& c : n.children) walk(*c);
    };
    walk(*root);
    return count;
}

std::string PostgresPlan::render(bool withEstimates, bool withActuals) const {
    if (!root) return "(no plan)\n";
    std::ostringstream s;
    renderNode(s, *root, "", true, true, withEstimates, withActuals);
    if (analyzed) {
        if (planningTimeMs) s << "Planning Time: " << num(*planningTimeMs, 3) << " ms\n";
        if (executionTimeMs) s << "Execution Time: " << num(*executionTimeMs, 3) << " ms\n";
    }
    return s.str();
}

Result<PostgresPlan> parseExplainJson(const std::string& json) {
    Result<JsonValuePtr> doc = parseJson(json);
    if (!doc.ok()) return Result<PostgresPlan>::failure(doc.errors());

    const JsonValue* planHolder = nullptr;
    const JsonValue& root       = **doc;

    // `EXPLAIN (FORMAT JSON)` returns an array of one object. Accept a bare object
    // too, so a caller that already unwrapped it is not punished for it.
    if (root.isArray()) {
        if (root.arrayItems.empty()) {
            return Result<PostgresPlan>::failure(
                explainError("EXPLAIN returned an empty JSON array.",
                             "Expected one element containing a \"Plan\" object."));
        }
        planHolder = root.arrayItems[0].get();
    } else if (root.isObject()) {
        planHolder = &root;
    } else {
        return Result<PostgresPlan>::failure(
            explainError("EXPLAIN output is neither a JSON array nor an object."));
    }

    const JsonValue* planNode = planHolder->member("Plan");
    if (!planNode || !planNode->isObject()) {
        return Result<PostgresPlan>::failure(explainError(
            "EXPLAIN output has no \"Plan\" object.",
            "Was the query run with EXPLAIN (FORMAT JSON)?"));
    }

    PostgresPlan plan;
    plan.rawJson         = json;
    plan.root            = readNode(*planNode, 0);
    plan.planningTimeMs  = planHolder->numberMember("Planning Time");
    plan.executionTimeMs = planHolder->numberMember("Execution Time");
    // An "Execution Time" key only appears when the query actually ran, which is the
    // most reliable signal that this was EXPLAIN ANALYZE rather than plain EXPLAIN.
    plan.analyzed = plan.executionTimeMs.has_value();

    if (!plan.root) {
        return Result<PostgresPlan>::failure(
            explainError("The \"Plan\" object could not be read."));
    }
    return Result<PostgresPlan>::success(std::move(plan));
}

}  // namespace qpe
