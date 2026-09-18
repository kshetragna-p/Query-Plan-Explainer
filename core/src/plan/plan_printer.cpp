#include "plan_printer.hpp"

#include <sstream>

namespace qpe {

namespace {

void printNode(std::ostringstream& s, const PlanNode& node, const std::string& prefix,
               bool isLast, bool isRoot, const PlanPrintOptions& opt) {
    std::ostringstream line;
    if (opt.showNodeIds) line << "#" << node.id << " ";
    line << node.label();

    if (opt.showRelations) line << "  rels=" << relationSetToString(node.relations);
    if (opt.showSchema)    line << "  schema=[" << node.outputSchema.toString() << "]";
    if (opt.showEstimates && node.estimates.any()) {
        line << "  (";
        bool first = true;
        if (node.estimates.estimatedRows) {
            line << "rows=" << *node.estimates.estimatedRows;
            first = false;
        }
        if (node.estimates.totalCost) {
            if (!first) line << " ";
            line << "cost=" << *node.estimates.totalCost;
        }
        line << ")";
    }

    if (isRoot) {
        s << line.str() << "\n";
    } else {
        s << prefix << (isLast ? "└── " : "├── ")
          << line.str() << "\n";
    }

    const std::string childPrefix =
        isRoot ? "" : prefix + (isLast ? "    " : "│   ");

    for (size_t i = 0; i < node.children.size(); ++i) {
        printNode(s, *node.children[i], childPrefix,
                  i + 1 == node.children.size(), false, opt);
    }
}

}  // namespace

std::string printLogicalPlan(const PlanNode& root, const PlanPrintOptions& options) {
    std::ostringstream s;
    printNode(s, root, "", true, true, options);
    return s.str();
}

std::string printLogicalPlan(const LogicalPlan& plan, const PlanPrintOptions& options) {
    return printLogicalPlan(plan.root(), options);
}

}  // namespace qpe
