#include "physical_node.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <sstream>

namespace qpe {

const char* toString(PhysicalOperatorType t) {
    switch (t) {
        case PhysicalOperatorType::PhysicalSeqScan:        return "PhysicalSeqScan";
        case PhysicalOperatorType::PhysicalFilter:         return "PhysicalFilter";
        case PhysicalOperatorType::PhysicalProject:        return "PhysicalProject";
        case PhysicalOperatorType::PhysicalNestedLoopJoin: return "PhysicalNestedLoopJoin";
        case PhysicalOperatorType::PhysicalHashJoin:       return "PhysicalHashJoin";
        case PhysicalOperatorType::PhysicalAggregate:      return "PhysicalAggregate";
        case PhysicalOperatorType::PhysicalSort:           return "PhysicalSort";
        case PhysicalOperatorType::PhysicalLimit:          return "PhysicalLimit";
    }
    return "PhysicalUnknown";
}

LogicalOperatorType logicalCounterpart(PhysicalOperatorType t) {
    switch (t) {
        case PhysicalOperatorType::PhysicalSeqScan:        return LogicalOperatorType::LogicalScan;
        case PhysicalOperatorType::PhysicalFilter:         return LogicalOperatorType::LogicalFilter;
        case PhysicalOperatorType::PhysicalProject:        return LogicalOperatorType::LogicalProject;
        case PhysicalOperatorType::PhysicalNestedLoopJoin: return LogicalOperatorType::LogicalJoin;
        case PhysicalOperatorType::PhysicalHashJoin:       return LogicalOperatorType::LogicalJoin;
        case PhysicalOperatorType::PhysicalAggregate:      return LogicalOperatorType::LogicalAggregate;
        case PhysicalOperatorType::PhysicalSort:           return LogicalOperatorType::LogicalSort;
        case PhysicalOperatorType::PhysicalLimit:          return LogicalOperatorType::LogicalLimit;
    }
    return LogicalOperatorType::LogicalScan;
}

namespace {

std::string cost(double v) {
    std::ostringstream s;
    if (std::abs(v) >= 1e7) {
        s.setf(std::ios::scientific);
        s.precision(3);
        s << v;
        return s.str();
    }
    s.setf(std::ios::fixed);
    s.precision(2);
    s << v;
    return s.str();
}

std::string rows(double v) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(1);
        s << v;
    }
    return s.str();
}

}  // namespace

double PhysicalNode::operatorOnlyCost() const {
    double childTotal = 0.0;
    for (const auto& c : children) childTotal += c->cost.total;
    return cost.total - childTotal;
}

std::string PhysicalNode::label() const {
    std::ostringstream s;
    s << toString(op);
    switch (op) {
        case PhysicalOperatorType::PhysicalSeqScan:
            s << " [" << tableName;
            if (!alias.empty() && alias != tableName) s << " AS " << alias;
            s << "]";
            break;
        case PhysicalOperatorType::PhysicalFilter:
            s << " [" << (predicate ? boundExpressionToString(*predicate) : "") << "]";
            break;
        case PhysicalOperatorType::PhysicalProject: {
            s << " [";
            for (size_t i = 0; i < projections.size(); ++i) {
                if (i) s << ", ";
                s << (i < projectionNames.size() && !projectionNames[i].empty()
                          ? projectionNames[i]
                          : boundExpressionToString(*projections[i]));
            }
            s << "]";
            break;
        }
        case PhysicalOperatorType::PhysicalHashJoin:
            s << " [" << toString(joinType) << ", "
              << (predicate ? boundExpressionToString(*predicate) : "no condition")
              << ", build on " << (buildOnRight ? "right" : "left") << "]";
            break;
        case PhysicalOperatorType::PhysicalNestedLoopJoin:
            s << " [" << toString(joinType) << ", "
              << (predicate ? boundExpressionToString(*predicate) : "no condition")
              << ", outer is " << (rightIsOuter ? "right" : "left") << "]";
            break;
        case PhysicalOperatorType::PhysicalAggregate: {
            s << " [group by ";
            if (groupingKeys.empty()) {
                s << "()";
            } else {
                for (size_t i = 0; i < groupingKeys.size(); ++i) {
                    if (i) s << ", ";
                    s << boundExpressionToString(*groupingKeys[i]);
                }
            }
            s << "; " << aggregates.size() << " aggregate"
              << (aggregates.size() == 1 ? "" : "s") << "]";
            break;
        }
        case PhysicalOperatorType::PhysicalSort: {
            s << " [";
            for (size_t i = 0; i < sortKeys.size(); ++i) {
                if (i) s << ", ";
                s << boundExpressionToString(*sortKeys[i]);
                if (i < sortDirections.size() && sortDirections[i] == SortDirection::Descending) {
                    s << " DESC";
                }
            }
            s << "]";
            break;
        }
        case PhysicalOperatorType::PhysicalLimit:
            s << " [" << limitCount << "]";
            break;
    }
    return s.str();
}

PhysicalNodePtr PhysicalNode::clone() const {
    auto n = std::make_unique<PhysicalNode>(op);
    n->id             = id;
    n->logicalId      = logicalId;
    n->outputSchema   = outputSchema;
    n->relations      = relations;
    n->cardinality    = cardinality;
    n->cost           = cost;
    n->costComponents = costComponents;
    n->rejected       = rejected;
    n->tableName      = tableName;
    n->alias          = alias;
    n->relation       = relation;
    n->pageCount      = pageCount;
    if (predicate) n->predicate = predicate->clone();
    n->joinType        = joinType;
    n->buildOnRight    = buildOnRight;
    n->rightIsOuter    = rightIsOuter;
    n->projectionNames = projectionNames;
    n->limitCount      = limitCount;
    n->sortDirections  = sortDirections;
    for (const auto& p : projections) n->projections.push_back(p->clone());
    for (const auto& g : groupingKeys) n->groupingKeys.push_back(g->clone());
    for (const auto& a : aggregates) n->aggregates.push_back(a->clone());
    for (const auto& k : sortKeys) n->sortKeys.push_back(k->clone());
    for (const auto& c : children) n->children.push_back(c->clone());
    return n;
}

size_t PhysicalPlan::nodeCount() const {
    size_t                                     count = 0;
    std::function<void(const PhysicalNode&)>   walk  = [&](const PhysicalNode& n) {
        count++;
        for (const auto& c : n.children) walk(*c);
    };
    walk(*root_);
    return count;
}

// ------------------------------------------------------------------ render ---

namespace {

void printNode(std::ostringstream& s, const PhysicalNode& node, const std::string& prefix,
               bool isLast, bool isRoot, const PhysicalPrintOptions& opt) {
    std::ostringstream line;
    if (opt.showIds) line << "#" << node.id << " ";
    line << node.label();

    if (opt.showRows || opt.showCosts) {
        line << "  (";
        bool first = true;
        if (opt.showRows) {
            line << "rows=" << rows(node.cardinality.rows);
            first = false;
        }
        if (opt.showCosts) {
            if (!first) line << " ";
            line << "cost=" << cost(node.cost.total);
            if (node.cost.startup > 0.0) line << " startup=" << cost(node.cost.startup);
            line << " self=" << cost(node.operatorOnlyCost());
        }
        line << ")";
    }
    if (opt.showConfidence) line << "  [" << toString(node.cardinality.confidence) << "]";
    if (opt.showSchema) line << "  schema=[" << node.outputSchema.toString() << "]";

    if (isRoot) {
        s << line.str() << "\n";
    } else {
        s << prefix << (isLast ? "└── " : "├── ") << line.str() << "\n";
    }

    const std::string childPrefix = isRoot ? "" : prefix + (isLast ? "    " : "│   ");
    const std::string detailPrefix = isRoot ? "  " : childPrefix + "  ";

    if (opt.showBreakdown) {
        for (const auto& c : node.costComponents) {
            s << detailPrefix << "· " << std::left << std::setw(28) << c.label << cost(c.value);
            if (!c.formula.empty()) s << "   = " << c.formula;
            s << "\n";
        }
        if (!node.cardinality.derivation.empty()) {
            s << detailPrefix << "· rows: " << node.cardinality.derivation << "\n";
        }
    }
    if (opt.showRejected) {
        for (const auto& r : node.rejected) {
            s << detailPrefix << "x rejected " << toString(r.type) << "  cost="
              << cost(r.cost.total) << "   " << r.reason << "\n";
        }
    }

    for (size_t i = 0; i < node.children.size(); ++i) {
        printNode(s, *node.children[i], childPrefix, i + 1 == node.children.size(), false, opt);
    }
}

}  // namespace

std::string renderPhysicalPlan(const PhysicalNode& root, const PhysicalPrintOptions& opts) {
    std::ostringstream s;
    printNode(s, root, "", true, true, opts);
    return s.str();
}

std::string renderCostBreakdown(const PhysicalNode& node) {
    std::ostringstream s;
    s << node.label() << "\n";
    s << std::string(std::min<size_t>(node.label().size(), 78), '-') << "\n";

    if (!node.children.empty()) {
        s << "Input rows:\n";
        for (size_t i = 0; i < node.children.size(); ++i) {
            const char* side = node.children.size() == 2 ? (i == 0 ? "left " : "right") : "input";
            s << "  " << side << " = " << rows(node.children[i]->cardinality.rows) << "\n";
        }
    }
    s << "Estimated output rows:\n  " << rows(node.cardinality.rows) << "   ["
      << toString(node.cardinality.confidence) << "]\n";
    if (!node.cardinality.derivation.empty()) {
        s << "  derivation: " << node.cardinality.derivation << "\n";
    }
    s << "Cost components:\n";
    for (const auto& c : node.costComponents) {
        s << "  " << std::left << std::setw(28) << c.label << std::right << std::setw(14)
          << cost(c.value);
        if (!c.formula.empty()) s << "   = " << c.formula;
        s << "\n";
    }
    s << "This operator alone:\n  " << cost(node.operatorOnlyCost()) << "\n";
    s << "Cumulative plan cost:\n  " << cost(node.cost.total);
    if (node.cost.startup > 0.0) s << "   (startup " << cost(node.cost.startup) << ")";
    s << "\n";
    if (!node.rejected.empty()) {
        s << "Rejected alternatives:\n";
        for (const auto& r : node.rejected) {
            s << "  " << std::left << std::setw(28) << toString(r.type) << std::right
              << std::setw(14) << cost(r.cost.total) << "   " << r.reason << "\n";
        }
    }
    return s.str();
}

}  // namespace qpe
