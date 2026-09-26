#include "plan_validator.hpp"

#include <set>
#include <sstream>

#include "../opt/predicate_utils.hpp"

namespace qpe {

namespace {

class Validator {
public:
    explicit Validator(NodeId nextId) : nextId_(nextId) {}

    void visit(const PlanNode& n) {
        for (const auto& c : n.children) visit(*c);
        checkId(n);
        checkArity(n);
        checkRelations(n);
        checkExpressions(n);
    }

    std::vector<std::string> problems;

private:
    std::string where(const PlanNode& n) const {
        return std::string(toString(n.op)) + " #" + std::to_string(n.id);
    }

    void report(const PlanNode& n, const std::string& msg) {
        problems.push_back(where(n) + ": " + msg);
    }

    void checkId(const PlanNode& n) {
        if (n.id == 0) report(n, "node id is 0");
        if (n.id >= nextId_) {
            report(n, "node id is not below nextNodeId " + std::to_string(nextId_));
        }
        if (!seen_.insert(n.id).second) report(n, "duplicate node id");
    }

    void checkArity(const PlanNode& n) {
        size_t expected = 1;
        if (n.op == LogicalOperatorType::LogicalScan) expected = 0;
        if (n.op == LogicalOperatorType::LogicalJoin) expected = 2;
        if (n.children.size() != expected) {
            report(n, "expected " + std::to_string(expected) + " children, has " +
                          std::to_string(n.children.size()));
        }
    }

    void checkRelations(const PlanNode& n) {
        RelationSet expected = 0;
        if (n.op == LogicalOperatorType::LogicalScan) {
            expected = relationSetOf(n.relation);
        } else {
            for (const auto& c : n.children) expected |= c->relations;
        }
        if (expected != n.relations) {
            report(n, "cached relations " + relationSetToString(n.relations) +
                          " != computed " + relationSetToString(expected));
        }
    }

    void requireComputable(const PlanNode& n, const BoundExpression& e,
                           const Schema& input, const char* what) {
        if (!isComputableFrom(e, input)) {
            report(n, std::string(what) + " `" + boundExpressionToString(e) +
                          "` is not computable from its input columns [" +
                          input.toString() + "]");
        }
    }

    void requireBoolean(const PlanNode& n, const BoundExpression& e, const char* what) {
        if (e.type != DataType::Boolean && e.type != DataType::Unknown) {
            report(n, std::string(what) + " is not boolean");
        }
    }

    void checkExpressions(const PlanNode& n) {
        if (n.children.empty()) return;
        const Schema& in = n.children[0]->outputSchema;

        switch (n.op) {
            case LogicalOperatorType::LogicalScan:
            case LogicalOperatorType::LogicalLimit:
                break;
            case LogicalOperatorType::LogicalFilter:
                if (!n.predicate) { report(n, "filter has no predicate"); break; }
                requireComputable(n, *n.predicate, in, "predicate");
                requireBoolean(n, *n.predicate, "predicate");
                break;
            case LogicalOperatorType::LogicalJoin: {
                if (n.children.size() != 2 || !n.predicate) break;
                const Schema both = Schema::concat(n.children[0]->outputSchema,
                                                   n.children[1]->outputSchema);
                requireComputable(n, *n.predicate, both, "join condition");
                requireBoolean(n, *n.predicate, "join condition");
                break;
            }
            case LogicalOperatorType::LogicalProject:
                for (const auto& e : n.projections) {
                    requireComputable(n, *e, in, "projection");
                }
                break;
            case LogicalOperatorType::LogicalSort:
                for (const auto& e : n.sortKeys) requireComputable(n, *e, in, "sort key");
                break;
            case LogicalOperatorType::LogicalAggregate:
                for (const auto& e : n.groupingKeys) {
                    requireComputable(n, *e, in, "grouping key");
                }
                for (const auto& a : n.aggregates) {
                    for (const auto& arg : a->arguments) {
                        requireComputable(n, *arg, in, "aggregate argument");
                    }
                }
                break;
        }
    }

    NodeId           nextId_;
    std::set<NodeId> seen_;
};

}  // namespace

std::vector<std::string> validatePlan(const PlanNode& root, NodeId nextNodeId) {
    Validator v(nextNodeId);
    v.visit(root);
    return v.problems;
}

std::vector<std::string> validatePlan(const LogicalPlan& plan) {
    return validatePlan(plan.root(), plan.nextNodeId());
}

}  // namespace qpe
