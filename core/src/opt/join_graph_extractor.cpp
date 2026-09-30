#include "join_graph_extractor.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

#include "predicate_utils.hpp"

namespace qpe {

namespace {

bool isInnerJoin(const PlanNode& n) {
    return n.op == LogicalOperatorType::LogicalJoin && n.joinType == JoinType::Inner;
}

/// Find the Scan inside a single-relation subtree, for its table name and alias.
const PlanNode* findScan(const PlanNode& n) {
    if (n.op == LogicalOperatorType::LogicalScan) return &n;
    for (const auto& c : n.children) {
        if (const PlanNode* s = findScan(*c)) return s;
    }
    return nullptr;
}

/// Walk the inner-join region, collecting leaves and conditions.
void collect(const PlanNode& node, JoinRegion& region) {
    if (!isInnerJoin(node)) {
        // A leaf of the region: one relation's input, cloned so the original plan
        // is untouched.
        JoinRelation rel;
        rel.subtree = node.clone();
        if (const PlanNode* scan = findScan(node)) {
            rel.tableName = scan->tableName;
            rel.alias     = scan->alias.empty() ? scan->tableName : scan->alias;
            rel.id        = scan->relation;
        }
        region.graph.addRelation(std::move(rel));
        return;
    }

    region.originalJoinIds.push_back(node.id);
    if (node.predicate) {
        for (auto& conjunct : splitConjuncts(*node.predicate)) {
            const RelationSet rels = conjunct->relations;
            // Count how many distinct relations it touches.
            int touched = 0;
            for (uint32_t i = 0; i < kMaxRelations; ++i) {
                if (relationSetContains(rels, i)) touched++;
            }
            if (touched >= 2) {
                JoinCondition c;
                c.relations  = rels;
                c.expression = std::move(conjunct);
                region.graph.addCondition(std::move(c));
            } else {
                // Single-relation or constant conjunct sitting in a join
                // condition: keep it, re-applied above the rebuilt region.
                region.residualConditions.push_back(std::move(conjunct));
            }
        }
    }
    collect(*node.children[0], region);
    collect(*node.children[1], region);
}

}  // namespace

std::string joinTreeSignature(const PlanNode& node) {
    if (node.op != LogicalOperatorType::LogicalJoin) {
        return relationSetToString(node.relations);
    }
    std::vector<std::string> conds;
    if (node.predicate) {
        for (const auto& c : splitConjuncts(*node.predicate)) {
            conds.push_back(boundExpressionToString(*c));
        }
    }
    std::sort(conds.begin(), conds.end());   // condition order must not matter
    std::ostringstream s;
    s << "(" << joinTreeSignature(*node.children[0]) << " |><| "
      << joinTreeSignature(*node.children[1]) << " on[";
    for (size_t i = 0; i < conds.size(); ++i) {
        if (i) s << ",";
        s << conds[i];
    }
    s << "])";
    return s.str();
}

std::optional<JoinRegion> extractJoinRegion(const PlanNode& node) {
    if (!isInnerJoin(node)) return std::nullopt;

    JoinRegion region;
    collect(node, region);

    // Fewer than two relations cannot be reordered; a relation appearing twice
    // would mean the plan is malformed, so guard against it too.
    if (region.graph.size() < 2) return std::nullopt;
    RelationSet seen = 0;
    for (const auto& r : region.graph.relations()) {
        if ((seen & r.set()) != 0) return std::nullopt;   // duplicate relation id
        seen |= r.set();
    }

    region.originalSignature = joinTreeSignature(node);
    return region;
}

}  // namespace qpe
