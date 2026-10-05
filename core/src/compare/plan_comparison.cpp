#include "plan_comparison.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <map>
#include <sstream>

namespace qpe {

const char* toString(Measurement::Source s) {
    switch (s) {
        case Measurement::Source::OurEstimate:      return "our estimate";
        case Measurement::Source::PostgresEstimate: return "PostgreSQL estimate";
        case Measurement::Source::PostgresActual:   return "PostgreSQL measured";
    }
    return "unknown";
}

const char* toString(Measurement::Unit u) {
    switch (u) {
        case Measurement::Unit::Rows:              return "rows";
        case Measurement::Unit::OurCostUnits:      return "our cost units";
        case Measurement::Unit::PostgresCostUnits: return "PostgreSQL cost units";
        case Measurement::Unit::Milliseconds:      return "ms";
    }
    return "unknown";
}

bool Measurement::comparable(const Measurement& a, const Measurement& b) {
    // Rows and time are physical quantities: a row is a row whoever counted it, and
    // a millisecond is a millisecond. Cost units are each model's private invention
    // and are comparable only within the same model.
    if (a.unit != b.unit) return false;
    switch (a.unit) {
        case Unit::Rows:
        case Unit::Milliseconds:
            return true;
        case Unit::OurCostUnits:
        case Unit::PostgresCostUnits:
            return a.source == b.source;
    }
    return false;
}

std::string Measurement::describe() const {
    std::ostringstream s;
    if (value == std::floor(value) && std::abs(value) < 1e15) {
        s << static_cast<long long>(value);
    } else {
        s.setf(std::ios::fixed);
        s.precision(unit == Unit::Milliseconds ? 3 : 2);
        s << value;
    }
    s << " " << toString(unit) << " (" << toString(source) << ")";
    return s.str();
}

const char* PlanComparison::unitsDisclaimer() {
    return
        "Our estimated cost is in OUR cost units; PostgreSQL's estimated cost is in\n"
        "PostgreSQL's cost units. The two models are unrelated, so the numbers are NOT\n"
        "comparable with each other and no ratio between them is computed or shown.\n"
        "Row counts ARE comparable, because a row is a row. PostgreSQL's execution time\n"
        "is the only measurement here; everything else on both sides is an estimate.";
}

namespace {

std::string num(double v, int precision = 2) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(precision);
        s << v;
    }
    return s.str();
}

std::string opt(const std::optional<Measurement>& m, int precision = 2) {
    if (!m.has_value()) return "-";
    return num(m->value, precision);
}

/// Render a physical plan tree into lines, for side-by-side display.
void ourLines(const PhysicalNode& n, const std::string& prefix, bool isLast, bool isRoot,
              std::vector<std::string>& out) {
    std::ostringstream line;
    if (isRoot) {
        line << n.label();
    } else {
        line << prefix << (isLast ? "└── " : "├── ") << n.label();
    }
    out.push_back(line.str());
    const std::string childPrefix = isRoot ? "" : prefix + (isLast ? "    " : "│   ");
    for (size_t i = 0; i < n.children.size(); ++i) {
        ourLines(*n.children[i], childPrefix, i + 1 == n.children.size(), false, out);
    }
}

void pgLines(const PostgresPlanNode& n, const std::string& prefix, bool isLast, bool isRoot,
             std::vector<std::string>& out) {
    std::ostringstream line;
    if (isRoot) {
        line << n.label();
    } else {
        line << prefix << (isLast ? "└── " : "├── ") << n.label();
    }
    out.push_back(line.str());
    const std::string childPrefix = isRoot ? "" : prefix + (isLast ? "    " : "│   ");
    for (size_t i = 0; i < n.children.size(); ++i) {
        pgLines(*n.children[i], childPrefix, i + 1 == n.children.size(), false, out);
    }
}

/// Visible width, treating a UTF-8 continuation byte as zero-width so the box
/// drawing characters in the tree do not throw the column alignment off.
size_t displayWidth(const std::string& s) {
    size_t w = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) w++;
    }
    return w;
}

/// Our per-relation subtree, paired with PostgreSQL's scan node for that relation.
struct RelationSubtree {
    const PhysicalNode* scan = nullptr;
    /// The topmost node that still covers ONLY this relation — so the scan itself, or
    /// the filter and projections stacked above it.
    const PhysicalNode* top = nullptr;
};

/// Find our scans, and for each the top of its single-relation subtree.
///
/// Why the top and not the scan: PostgreSQL does not have a separate Filter node. It
/// folds a filter into the scan below it, so `Seq Scan on orders` reports rows AFTER
/// filtering. Our tree keeps Filter separate, so our `PhysicalSeqScan` reports rows
/// BEFORE filtering.
///
/// Pairing the two scan nodes directly therefore compares a pre-filter count against a
/// post-filter one, and reports an estimation error where there is none — on the sample
/// database it made a perfect estimate look 10% out. The comparable quantity is the
/// output of our whole single-relation subtree, which is what PostgreSQL's scan node
/// emits.
void collectOurScans(const PhysicalNode& n, const PhysicalNode* topOfSingleRelation,
                     std::map<std::string, RelationSubtree>& byRelation) {
    // A node covering exactly one relation is a candidate for the top of that
    // relation's subtree; the highest such node on the path is the one we want.
    const bool singleRelation = (n.relations != 0) && ((n.relations & (n.relations - 1)) == 0);
    const PhysicalNode* top = singleRelation ? (topOfSingleRelation ? topOfSingleRelation : &n)
                                            : nullptr;

    if (n.op == PhysicalOperatorType::PhysicalSeqScan && !n.tableName.empty()) {
        // Key on alias where present: a self-join has two scans of one table, and
        // keying on the table name alone would silently drop one.
        const std::string key = n.alias.empty() ? n.tableName : n.alias;
        RelationSubtree entry;
        entry.scan = &n;
        entry.top  = top ? top : &n;
        byRelation.emplace(key, entry);
    }
    for (const auto& c : n.children) collectOurScans(*c, top, byRelation);
}

void collectPgScans(const PostgresPlanNode& n,
                    std::map<std::string, const PostgresPlanNode*>& byRelation) {
    if (!n.relationName.empty()) {
        const std::string key = n.alias.empty() ? n.relationName : n.alias;
        byRelation.emplace(key, &n);
    }
    for (const auto& c : n.children) collectPgScans(*c, byRelation);
}

void collectOurJoins(const PhysicalNode& n, std::vector<const PhysicalNode*>& out) {
    if (n.op == PhysicalOperatorType::PhysicalHashJoin ||
        n.op == PhysicalOperatorType::PhysicalNestedLoopJoin) {
        out.push_back(&n);
    }
    for (const auto& c : n.children) collectOurJoins(*c, out);
}

void collectPgJoins(const PostgresPlanNode& n, std::vector<const PostgresPlanNode*>& out) {
    const std::string& t = n.nodeType;
    if (t == "Hash Join" || t == "Nested Loop" || t == "Merge Join") out.push_back(&n);
    for (const auto& c : n.children) collectPgJoins(*c, out);
}

}  // namespace

// --------------------------------------------------------- operator mapping ---

std::optional<bool> PlanComparer::sameOperatorKind(const std::string& ourOperator,
                                                   const std::string& postgresNodeType) {
    if (ourOperator.empty() || postgresNodeType.empty()) return std::nullopt;

    // A deliberately small, explicit table. Anything not in it returns nullopt,
    // because "we do not know whether these are the same kind of operator" is a
    // useful answer and "they differ" would be a false claim about, say, our
    // PhysicalSeqScan versus PostgreSQL's Index Only Scan — which are genuinely
    // different choices, not a mismatch in naming.
    static const std::map<std::string, std::string> ourToPg = {
        {"PhysicalSeqScan", "Seq Scan"},
        {"PhysicalHashJoin", "Hash Join"},
        {"PhysicalNestedLoopJoin", "Nested Loop"},
        {"PhysicalSort", "Sort"},
        {"PhysicalLimit", "Limit"},
        {"PhysicalAggregate", "Aggregate"},
    };

    auto it = ourToPg.find(ourOperator);
    if (it == ourToPg.end()) return std::nullopt;

    if (it->second == postgresNodeType) return true;

    // Aggregate has several PostgreSQL spellings that all mean "aggregate".
    if (ourOperator == "PhysicalAggregate" &&
        (postgresNodeType == "HashAggregate" || postgresNodeType == "GroupAggregate" ||
         postgresNodeType == "Aggregate")) {
        return true;
    }
    // Our filter and projection have no separate PostgreSQL node: PostgreSQL folds a
    // filter into the scan it sits above, and projection into any node's target list.
    // Reporting a mismatch for those would be an artefact of plan representation
    // rather than a real difference of strategy.
    if (ourOperator == "PhysicalFilter" || ourOperator == "PhysicalProject") {
        return std::nullopt;
    }
    return false;
}

// ---------------------------------------------------------------- compare -----

PlanComparison PlanComparer::compare(std::string sql, const PhysicalNode& ourPlan,
                                     const PostgresPlan* postgresPlan) {
    PlanComparison c;
    c.sql     = std::move(sql);
    c.ourPlan = ourPlan.clone();

    c.ourEstimatedCost = Measurement{Measurement::Source::OurEstimate,
                                     Measurement::Unit::OurCostUnits, ourPlan.cost.total};
    c.ourEstimatedRows = Measurement{Measurement::Source::OurEstimate,
                                     Measurement::Unit::Rows, ourPlan.cardinality.rows};
    c.ourEstimatesUsedDefaults =
        (ourPlan.cardinality.confidence != EstimateConfidence::FromStatistics);

    if (!postgresPlan || !postgresPlan->root) {
        c.postgresUnavailableReason =
            "No PostgreSQL plan was supplied, so only our own plan is shown.";
        return c;
    }

    const PostgresPlanNode& pgRoot = *postgresPlan->root;
    c.postgresPlan     = pgRoot.clone();
    c.postgresExecuted = postgresPlan->analyzed;

    if (pgRoot.totalCost.has_value()) {
        c.postgresEstimatedCost = Measurement{Measurement::Source::PostgresEstimate,
                                             Measurement::Unit::PostgresCostUnits,
                                             *pgRoot.totalCost};
    }
    if (pgRoot.planRows.has_value()) {
        c.postgresEstimatedRows = Measurement{Measurement::Source::PostgresEstimate,
                                             Measurement::Unit::Rows, *pgRoot.planRows};
    }
    // Actuals exist only under EXPLAIN ANALYZE, and only then are they populated.
    if (const std::optional<double> actual = pgRoot.totalActualRows()) {
        c.actualRows = Measurement{Measurement::Source::PostgresActual,
                                   Measurement::Unit::Rows, *actual};
    }
    if (postgresPlan->executionTimeMs.has_value()) {
        c.actualExecutionTime = Measurement{Measurement::Source::PostgresActual,
                                            Measurement::Unit::Milliseconds,
                                            *postgresPlan->executionTimeMs};
    }
    if (postgresPlan->planningTimeMs.has_value()) {
        c.postgresPlanningTime = Measurement{Measurement::Source::PostgresActual,
                                             Measurement::Unit::Milliseconds,
                                             *postgresPlan->planningTimeMs};
    }

    // --- per-operator, paired by relation for scans -------------------------
    std::map<std::string, RelationSubtree>          ourScans;
    std::map<std::string, const PostgresPlanNode*>  pgScans;
    collectOurScans(ourPlan, nullptr, ourScans);
    collectPgScans(pgRoot, pgScans);

    std::vector<std::string> relations;
    for (const auto& [name, _] : ourScans) relations.push_back(name);
    for (const auto& [name, _] : pgScans) {
        if (std::find(relations.begin(), relations.end(), name) == relations.end()) {
            relations.push_back(name);
        }
    }
    std::sort(relations.begin(), relations.end());

    for (const std::string& relation : relations) {
        OperatorComparison o;
        o.relation = relation;

        auto ourIt = ourScans.find(relation);
        auto pgIt  = pgScans.find(relation);

        if (ourIt != ourScans.end()) {
            const PhysicalNode* scan = ourIt->second.scan;
            const PhysicalNode* top  = ourIt->second.top;
            o.ourOperator = toString(scan->op);
            // Rows and cost from the TOP of our single-relation subtree, which is what
            // PostgreSQL's scan node is comparable with (see collectOurScans).
            o.ourEstimatedRows = Measurement{Measurement::Source::OurEstimate,
                                             Measurement::Unit::Rows,
                                             top->cardinality.rows};
            o.ourEstimatedCost = Measurement{Measurement::Source::OurEstimate,
                                             Measurement::Unit::OurCostUnits,
                                             top->cost.total};
            if (top != scan) {
                // Say so, or a reader comparing this row against our rendered plan
                // would not find the number anywhere in it.
                o.ourOperator += " (+filter)";
            }
        }
        if (pgIt != pgScans.end()) {
            o.postgresOperator = pgIt->second->nodeType;
            if (pgIt->second->planRows.has_value()) {
                o.postgresEstimatedRows = Measurement{Measurement::Source::PostgresEstimate,
                                                      Measurement::Unit::Rows,
                                                      *pgIt->second->planRows};
            }
            if (pgIt->second->totalCost.has_value()) {
                o.postgresEstimatedCost = Measurement{Measurement::Source::PostgresEstimate,
                                                      Measurement::Unit::PostgresCostUnits,
                                                      *pgIt->second->totalCost};
            }
            if (const std::optional<double> actual = pgIt->second->totalActualRows()) {
                o.postgresActualRows = Measurement{Measurement::Source::PostgresActual,
                                                   Measurement::Unit::Rows, *actual};
            }
            if (pgIt->second->actualTotalTimeMs.has_value()) {
                o.postgresActualTime = Measurement{Measurement::Source::PostgresActual,
                                                   Measurement::Unit::Milliseconds,
                                                   *pgIt->second->actualTotalTimeMs};
            }
        }

        o.sameOperatorKind = sameOperatorKind(o.ourOperator, o.postgresOperator);

        // Accuracy ratios, and ONLY for rows. Rows are commensurable; cost units are
        // not, so no cost ratio is computed anywhere in this file.
        if (o.postgresActualRows.has_value() && o.postgresActualRows->value > 0.0) {
            if (o.ourEstimatedRows.has_value()) {
                o.ourRowEstimateRatio =
                    o.ourEstimatedRows->value / o.postgresActualRows->value;
            }
            if (o.postgresEstimatedRows.has_value()) {
                o.postgresRowEstimateRatio =
                    o.postgresEstimatedRows->value / o.postgresActualRows->value;
            }
        }

        c.operators.push_back(std::move(o));
    }

    // Joins, reported as a set rather than paired: two planners can produce
    // different join trees, so a positional pairing would be confident nonsense.
    std::vector<const PhysicalNode*>     ourJoins;
    std::vector<const PostgresPlanNode*> pgJoins;
    collectOurJoins(ourPlan, ourJoins);
    collectPgJoins(pgRoot, pgJoins);

    const size_t joinCount = std::max(ourJoins.size(), pgJoins.size());
    for (size_t i = 0; i < joinCount; ++i) {
        OperatorComparison o;
        o.relation = "(join " + std::to_string(i + 1) + ")";
        if (i < ourJoins.size()) {
            o.ourOperator      = toString(ourJoins[i]->op);
            o.ourEstimatedRows = Measurement{Measurement::Source::OurEstimate,
                                             Measurement::Unit::Rows,
                                             ourJoins[i]->cardinality.rows};
            o.ourEstimatedCost = Measurement{Measurement::Source::OurEstimate,
                                             Measurement::Unit::OurCostUnits,
                                             ourJoins[i]->cost.total};
        }
        if (i < pgJoins.size()) {
            o.postgresOperator = pgJoins[i]->nodeType;
            if (pgJoins[i]->planRows.has_value()) {
                o.postgresEstimatedRows = Measurement{Measurement::Source::PostgresEstimate,
                                                      Measurement::Unit::Rows,
                                                      *pgJoins[i]->planRows};
            }
            if (pgJoins[i]->totalCost.has_value()) {
                o.postgresEstimatedCost = Measurement{Measurement::Source::PostgresEstimate,
                                                      Measurement::Unit::PostgresCostUnits,
                                                      *pgJoins[i]->totalCost};
            }
            if (const std::optional<double> actual = pgJoins[i]->totalActualRows()) {
                o.postgresActualRows = Measurement{Measurement::Source::PostgresActual,
                                                   Measurement::Unit::Rows, *actual};
            }
        }
        o.sameOperatorKind = sameOperatorKind(o.ourOperator, o.postgresOperator);
        if (o.postgresActualRows.has_value() && o.postgresActualRows->value > 0.0) {
            if (o.ourEstimatedRows) {
                o.ourRowEstimateRatio = o.ourEstimatedRows->value / o.postgresActualRows->value;
            }
            if (o.postgresEstimatedRows) {
                o.postgresRowEstimateRatio =
                    o.postgresEstimatedRows->value / o.postgresActualRows->value;
            }
        }
        c.operators.push_back(std::move(o));
    }

    return c;
}

PlanComparison PlanComparer::ourPlanOnly(std::string sql, const PhysicalNode& ourPlan,
                                         std::string unavailableReason) {
    PlanComparison c = compare(std::move(sql), ourPlan, nullptr);
    c.postgresUnavailableReason = std::move(unavailableReason);
    return c;
}

// ----------------------------------------------------------------- render ----

size_t PlanComparison::ourNodeCount() const {
    if (!ourPlan) return 0;
    size_t                                       n    = 0;
    std::function<void(const PhysicalNode&)>     walk = [&](const PhysicalNode& x) {
        n++;
        for (const auto& c : x.children) walk(*c);
    };
    walk(*ourPlan);
    return n;
}

size_t PlanComparison::postgresNodeCount() const {
    if (!postgresPlan) return 0;
    size_t                                          n    = 0;
    std::function<void(const PostgresPlanNode&)>    walk = [&](const PostgresPlanNode& x) {
        n++;
        for (const auto& c : x.children) walk(*c);
    };
    walk(*postgresPlan);
    return n;
}

std::string PlanComparison::renderSideBySide() const {
    std::vector<std::string> left;
    std::vector<std::string> right;
    if (ourPlan) ourLines(*ourPlan, "", true, true, left);
    if (postgresPlan) pgLines(*postgresPlan, "", true, true, right);

    size_t leftWidth = std::string("OUR OPTIMIZER").size();
    for (const auto& l : left) leftWidth = std::max(leftWidth, displayWidth(l));
    leftWidth = std::min<size_t>(leftWidth, 68);

    std::ostringstream s;
    auto pad = [&](const std::string& text) {
        const size_t w = displayWidth(text);
        s << text;
        if (w < leftWidth) s << std::string(leftWidth - w, ' ');
    };

    pad("OUR OPTIMIZER");
    s << "   |   POSTGRESQL\n";
    s << std::string(leftWidth, '-') << "---+---" << std::string(28, '-') << "\n";

    const size_t rows = std::max(left.size(), right.size());
    for (size_t i = 0; i < rows; ++i) {
        pad(i < left.size() ? left[i] : std::string());
        s << "   |   " << (i < right.size() ? right[i] : std::string()) << "\n";
    }
    if (right.empty()) {
        s << "\n(no PostgreSQL plan: " << postgresUnavailableReason << ")\n";
    }
    return s.str();
}

std::string PlanComparison::renderOperatorTable() const {
    if (operators.empty()) return "(no operators to compare)\n";

    std::ostringstream s;
    s << std::left << std::setw(14) << "relation" << std::setw(28) << "ours" << std::setw(14)
      << "postgres" << std::right << std::setw(12) << "our rows" << std::setw(12) << "pg rows"
      << std::setw(12) << "actual" << std::setw(10) << "ours x" << std::setw(10) << "pg x"
      << "\n";
    s << std::string(112, '-') << "\n";

    for (const auto& o : operators) {
        s << std::left << std::setw(14) << o.relation << std::setw(28)
          << (o.ourOperator.empty() ? "-" : o.ourOperator) << std::setw(14)
          << (o.postgresOperator.empty() ? "-" : o.postgresOperator) << std::right
          << std::setw(12) << opt(o.ourEstimatedRows) << std::setw(12)
          << opt(o.postgresEstimatedRows) << std::setw(12) << opt(o.postgresActualRows)
          << std::setw(10)
          << (o.ourRowEstimateRatio ? num(*o.ourRowEstimateRatio, 2) : "-") << std::setw(10)
          << (o.postgresRowEstimateRatio ? num(*o.postgresRowEstimateRatio, 2) : "-") << "\n";
    }
    s << "\n'ours x' and 'pg x' are estimated rows divided by ACTUAL rows: 1.00 is a "
         "perfect\nestimate, 10 overestimates tenfold, 0.1 underestimates tenfold. Only "
         "row counts\nare compared this way, because rows are the one quantity both "
         "systems measure\nin the same unit.\n";
    return s.str();
}

std::string PlanComparison::render() const {
    std::ostringstream s;
    s << "=== PLAN COMPARISON ===\n";
    s << "Query: " << sql << "\n\n";
    s << renderSideBySide() << "\n";

    s << "Our plan:        " << ourNodeCount() << " nodes\n";
    s << "PostgreSQL plan: " << postgresNodeCount() << " nodes\n\n";

    s << "Separate measurements, deliberately NOT combined:\n";
    s << "  Our estimated cost .............. "
      << (ourEstimatedCost ? ourEstimatedCost->describe() : "-") << "\n";
    s << "  PostgreSQL estimated cost ....... "
      << (postgresEstimatedCost ? postgresEstimatedCost->describe() : "-") << "\n";
    s << "  Our estimated rows .............. "
      << (ourEstimatedRows ? ourEstimatedRows->describe() : "-") << "\n";
    s << "  PostgreSQL estimated rows ....... "
      << (postgresEstimatedRows ? postgresEstimatedRows->describe() : "-") << "\n";
    s << "  PostgreSQL actual rows .......... "
      << (actualRows ? actualRows->describe() : "- (EXPLAIN ANALYZE not run)") << "\n";
    s << "  PostgreSQL execution time ....... "
      << (actualExecutionTime ? actualExecutionTime->describe() : "- (EXPLAIN ANALYZE not run)")
      << "\n";
    s << "  PostgreSQL planning time ........ "
      << (postgresPlanningTime ? postgresPlanningTime->describe() : "-") << "\n\n";

    s << "Our statistics source: "
      << (ourStatisticsSource.empty() ? "(unspecified)" : ourStatisticsSource) << "\n";
    if (ourEstimatesUsedDefaults) {
        s << "NOTE: at least one of our estimates rests on a documented default rather "
             "than\n      a supplied statistic.\n";
    }
    if (postgresExecuted) {
        s << "PostgreSQL EXECUTED this query (EXPLAIN ANALYZE).\n";
    } else if (postgresPlan) {
        s << "PostgreSQL planned but did NOT execute this query (plain EXPLAIN).\n";
    }
    s << "\n" << renderOperatorTable();
    s << "\n" << unitsDisclaimer() << "\n";
    s << "\nOur optimizer is an educational implementation. PostgreSQL's execution is "
         "the\nmeasured real-world result; where the two disagree, PostgreSQL is the "
         "reference.\n";
    return s.str();
}

}  // namespace qpe
