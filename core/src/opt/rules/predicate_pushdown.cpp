#include "predicate_pushdown.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <utility>

#include "../join_pushdown_policy.hpp"
#include "../predicate_utils.hpp"

namespace qpe {

namespace {

constexpr const char* kRuleName = "PredicatePushdown";

enum class ConjunctOrigin { Filter, JoinCondition };
enum class Side { None, Left, Right };

/// One operator a conjunct has been moved below.
struct Step {
    NodeId              id;
    LogicalOperatorType op;
    Side                side;
};

/// A single conjunct travelling down the plan.
struct Conjunct {
    BoundExprPtr      expr;
    ConjunctOrigin    origin = ConjunctOrigin::Filter;
    NodeId            source = 0;      ///< the filter or join it came from
    std::vector<Step> crossed;         ///< operators it has moved below
    std::string       blockedReason;   ///< set when an operator stops it
    NodeId            blockedAt = 0;
};

std::string opName(LogicalOperatorType op) { return toString(op); }

std::string nodeRef(LogicalOperatorType op, NodeId id) {
    return opName(op) + " #" + std::to_string(id);
}

// ===========================================================================

class PushdownPass {
public:
    explicit PushdownPass(RuleContext& ctx) : ctx_(ctx) {}

    PlanNodePtr visit(PlanNodePtr node, std::vector<Conjunct> pending) {
        switch (node->op) {
            case LogicalOperatorType::LogicalFilter:    return visitFilter(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalJoin:      return visitJoin(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalProject:   return visitProject(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalSort:      return visitSort(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalLimit:     return visitLimit(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalAggregate: return visitAggregate(std::move(node), std::move(pending));
            case LogicalOperatorType::LogicalScan:      return place(std::move(node), std::move(pending));
        }
        return node;
    }

    bool changed() const { return changed_; }

private:
    // ------------------------------------------------------------- Filter ---
    PlanNodePtr visitFilter(PlanNodePtr node, std::vector<Conjunct> pending) {
        PlanNodePtr child = std::move(node->children[0]);
        if (!node->predicate) return visit(std::move(child), std::move(pending));

        auto own = splitConjuncts(*node->predicate);
        sources_[node->id] = SourceFilter{node->predicate->clone(), own.size()};

        // This filter's own conjuncts first, then anything arriving from above:
        // when two stacked filters merge, the lower one's predicate reads first.
        std::vector<Conjunct> next;
        for (auto& e : own) {
            Conjunct c;
            c.expr   = std::move(e);
            c.origin = ConjunctOrigin::Filter;
            c.source = node->id;
            next.push_back(std::move(c));
        }
        for (auto& c : pending) next.push_back(std::move(c));

        // The Filter node itself is dissolved. Its ID is reused by place() for
        // the first group of its conjuncts that lands somewhere.
        return visit(std::move(child), std::move(next));
    }

    // --------------------------------------------------------------- Join ---
    PlanNodePtr visitJoin(PlanNodePtr node, std::vector<Conjunct> pending) {
        const JoinPushdownPolicy policy = pushdownPolicyFor(node->joinType);
        const PlanNode& left  = *node->children[0];
        const PlanNode& right = *node->children[1];

        auto fits = [](const BoundExpression& e, const PlanNode& child) {
            return relationSetSubsetOf(e.relations, child.relations) &&
                   isComputableFrom(e, child.outputSchema);
        };

        std::vector<Conjunct>     toLeft, toRight, keepAbove;
        std::vector<BoundExprPtr> condition;
        bool conditionChanged = false;

        // 1. The join's own ON conjuncts. For an inner join, ON and WHERE mean
        //    the same thing, so an ON conjunct using one input is a filter on it.
        if (node->predicate) {
            for (auto& e : splitConjuncts(*node->predicate)) {
                const bool deterministic = !containsScalarFunction(*e);
                if (deterministic && policy.onToLeft && fits(*e, left)) {
                    toLeft.push_back(fromJoinCondition(std::move(e), *node, Side::Left));
                    conditionChanged = true;
                } else if (deterministic && policy.onToRight && fits(*e, right)) {
                    toRight.push_back(fromJoinCondition(std::move(e), *node, Side::Right));
                    conditionChanged = true;
                } else {
                    condition.push_back(std::move(e));
                }
            }
        }

        // 2. Conjuncts arriving from above.
        const Schema joinInput = Schema::concat(left.outputSchema, right.outputSchema);
        for (auto& c : pending) {
            if (containsScalarFunction(*c.expr)) {
                block(c, *node,
                      "it calls a function whose determinism is unknown (there is no "
                      "function catalog yet). Moving it below " + nodeRef(node->op, node->id) +
                      " would change how many times it is evaluated, so it stays put");
                keepAbove.push_back(std::move(c));
            } else if (policy.whereToLeft && fits(*c.expr, left)) {
                c.crossed.push_back({node->id, node->op, Side::Left});
                toLeft.push_back(std::move(c));
            } else if (policy.whereToRight && fits(*c.expr, right)) {
                c.crossed.push_back({node->id, node->op, Side::Right});
                toRight.push_back(std::move(c));
            } else if (policy.whereIntoCondition && isComputableFrom(*c.expr, joinInput)) {
                emitMergedIntoJoin(c, *node);
                condition.push_back(std::move(c.expr));
                conditionChanged = true;
            } else {
                block(c, *node,
                      std::string("the join type is ") + toString(node->joinType) +
                      ", for which predicate movement is not yet supported; leaving it "
                      "above the join is always correct");
                keepAbove.push_back(std::move(c));
            }
        }

        node->children[0] = visit(std::move(node->children[0]), std::move(toLeft));
        node->children[1] = visit(std::move(node->children[1]), std::move(toRight));
        if (conditionChanged) node->predicate = combineConjuncts(std::move(condition));
        node->recomputeDerivedFields();
        return place(std::move(node), std::move(keepAbove));
    }

    Conjunct fromJoinCondition(BoundExprPtr e, const PlanNode& join, Side side) {
        Conjunct c;
        c.expr   = std::move(e);
        c.origin = ConjunctOrigin::JoinCondition;
        c.source = join.id;
        c.crossed.push_back({join.id, join.op, side});
        return c;
    }

    // ------------------------------------------------------------ Project ---
    PlanNodePtr visitProject(PlanNodePtr node, std::vector<Conjunct> pending) {
        const Schema& input = node->children[0]->outputSchema;
        std::vector<Conjunct> passing, stay;
        for (auto& c : pending) {
            if (c.expr->containsAggregate()) {
                block(c, *node, "it uses an aggregate result, which does not exist below " +
                                    nodeRef(node->op, node->id));
                stay.push_back(std::move(c));
            } else if (!isComputableFrom(*c.expr, input)) {
                block(c, *node, "it uses a column that " + nodeRef(node->op, node->id) +
                                    "'s input does not provide");
                stay.push_back(std::move(c));
            } else {
                c.crossed.push_back({node->id, node->op, Side::None});
                passing.push_back(std::move(c));
            }
        }
        node->children[0] = visit(std::move(node->children[0]), std::move(passing));
        node->recomputeDerivedFields();
        return place(std::move(node), std::move(stay));
    }

    // --------------------------------------------------------------- Sort ---
    PlanNodePtr visitSort(PlanNodePtr node, std::vector<Conjunct> pending) {
        for (auto& c : pending) c.crossed.push_back({node->id, node->op, Side::None});
        node->children[0] = visit(std::move(node->children[0]), std::move(pending));
        node->recomputeDerivedFields();
        return node;
    }

    // -------------------------------------------------------------- Limit ---
    PlanNodePtr visitLimit(PlanNodePtr node, std::vector<Conjunct> pending) {
        node->children[0] = visit(std::move(node->children[0]), {});
        node->recomputeDerivedFields();
        for (auto& c : pending) {
            block(c, *node,
                  "a filter cannot move below LIMIT " + std::to_string(node->limitCount) +
                  ": filtering first would change WHICH rows the limit keeps, not just "
                  "how many survive");
        }
        return place(std::move(node), std::move(pending));
    }

    // ---------------------------------------------------------- Aggregate ---
    PlanNodePtr visitAggregate(PlanNodePtr node, std::vector<Conjunct> pending) {
        std::vector<Conjunct> passing, stay;
        for (auto& c : pending) {
            std::string why;
            if (node->groupingKeys.empty()) {
                why = "aggregate #" + std::to_string(node->id) +
                      " has no GROUP BY, so it always returns exactly one row, even for "
                      "empty input. Filtering its input could never remove that row";
            } else if (c.expr->containsAggregate()) {
                why = "it uses an aggregate result, which only exists above aggregate #" +
                      std::to_string(node->id);
            } else if (containsScalarFunction(*c.expr)) {
                why = "it calls a function whose determinism is unknown";
            } else {
                const std::string missing = firstNonGroupingColumn(*c.expr, *node);
                if (!missing.empty()) {
                    why = "`" + missing + "` is not a grouping key of aggregate #" +
                          std::to_string(node->id) +
                          ". Below the aggregate it would filter individual rows, changing "
                          "the aggregated values instead of removing whole groups";
                }
            }

            if (why.empty()) {
                c.crossed.push_back({node->id, node->op, Side::None});
                passing.push_back(std::move(c));
            } else {
                block(c, *node, why);
                stay.push_back(std::move(c));
            }
        }
        node->children[0] = visit(std::move(node->children[0]), std::move(passing));
        node->recomputeDerivedFields();
        return place(std::move(node), std::move(stay));
    }

    /// First column the expression uses that is not a plain grouping-key column,
    /// or "" if every column is one.
    static std::string firstNonGroupingColumn(const BoundExpression& e, const PlanNode& agg) {
        std::vector<const BoundExpression*> cols;
        collectColumnRefs(e, cols);
        for (const BoundExpression* col : cols) {
            bool isKey = false;
            for (const auto& key : agg.groupingKeys) {
                if (key->kind == BoundExprKind::ColumnRef && key->relation == col->relation &&
                    key->columnIndex == col->columnIndex) {
                    isKey = true;
                    break;
                }
            }
            if (!isKey) return boundExpressionToString(*col);
        }
        return {};
    }

    // ------------------------------------------------------------ placing ---

    /// Put `conjuncts` in a Filter directly above `node` (the subtree has
    /// already been processed). This is where IDs are chosen and events emitted.
    PlanNodePtr place(PlanNodePtr node, std::vector<Conjunct> conjuncts) {
        if (conjuncts.empty()) return node;

        // ID: reuse the first source filter whose ID is still free, so a filter
        // that moves keeps its identity. Mint a new ID only for a genuinely new
        // node — a split-off part of a filter, or conjuncts from an ON clause.
        NodeId id = 0;
        for (const auto& c : conjuncts) {
            if (c.origin == ConjunctOrigin::Filter && usedIds_.count(c.source) == 0) {
                id = c.source;
                break;
            }
        }
        if (id == 0) id = ctx_.mintNodeId();
        usedIds_.insert(id);

        // Distinct source filters landing together => a merge.
        std::vector<NodeId> filterSources;
        for (const auto& c : conjuncts) {
            if (c.origin == ConjunctOrigin::Filter &&
                std::find(filterSources.begin(), filterSources.end(), c.source) ==
                    filterSources.end()) {
                filterSources.push_back(c.source);
            }
        }

        // Events are emitted before the expressions are moved into the new node.
        for (const auto& c : conjuncts) {
            if (!c.crossed.empty()) emitPushed(c, id, *node);
            if (!c.blockedReason.empty()) emitBlocked(c, id);
        }
        if (filterSources.size() > 1) emitFiltersMerged(filterSources, id, *node);

        // If this group is exactly one untouched filter, keep its original
        // predicate verbatim rather than re-associating its ANDs.
        BoundExprPtr predicate;
        const bool untouched =
            filterSources.size() == 1 && filterSources[0] == id &&
            std::all_of(conjuncts.begin(), conjuncts.end(), [](const Conjunct& c) {
                return c.origin == ConjunctOrigin::Filter && c.crossed.empty();
            }) &&
            sources_.count(id) != 0 && sources_[id].conjunctCount == conjuncts.size();

        if (untouched) {
            predicate = sources_[id].original->clone();
        } else {
            std::vector<BoundExprPtr> exprs;
            for (auto& c : conjuncts) exprs.push_back(std::move(c.expr));
            predicate = combineConjuncts(std::move(exprs));
        }

        auto filter = std::make_unique<PlanNode>(LogicalOperatorType::LogicalFilter);
        filter->id        = id;
        filter->predicate = std::move(predicate);
        filter->children.push_back(std::move(node));
        filter->recomputeDerivedFields();
        return filter;
    }

    void block(Conjunct& c, const PlanNode& at, const std::string& why) {
        c.blockedReason = why;
        c.blockedAt     = at.id;
        blockedAtOp_[at.id] = at.op;
    }

    // ------------------------------------------------------------- events ---

    std::string describeRelations(RelationSet rels) const {
        std::vector<std::string> names;
        for (uint32_t i = 0; i < kMaxRelations; ++i) {
            if (!relationSetContains(rels, i)) continue;
            auto it = ctx_.relationNames.find(i);
            names.push_back("`" + (it != ctx_.relationNames.end() ? it->second
                                                                   : "R" + std::to_string(i)) +
                            "`");
        }
        std::ostringstream s;
        for (size_t i = 0; i < names.size(); ++i) {
            if (i) s << (i + 1 == names.size() ? " and " : ", ");
            s << names[i];
        }
        return s.str();
    }

    std::string origin(const Conjunct& c) const {
        if (c.origin == ConjunctOrigin::JoinCondition) {
            return "the ON condition of LogicalJoin #" + std::to_string(c.source);
        }
        return "LogicalFilter #" + std::to_string(c.source);
    }

    static std::string idList(const std::vector<NodeId>& ids) {
        std::ostringstream s;
        for (size_t i = 0; i < ids.size(); ++i) {
            if (i) s << (i + 1 == ids.size() ? " and " : ", ");
            s << "#" << ids[i];
        }
        return s.str();
    }

    /// Compose the explanation from the structural facts: which relations the
    /// predicate uses, and which kinds of operator it moved below.
    std::string pushedReason(const Conjunct& c, const std::string& pred) const {
        std::ostringstream r;
        r << "Predicate `" << pred << "` ";
        if (c.expr->relations == 0) {
            r << "uses no columns (it is a constant condition), so it can be evaluated "
                 "anywhere below the operators it was above.";
        } else {
            r << "uses only columns of " << describeRelations(c.expr->relations) << ".";
        }

        std::vector<NodeId> joins, projects, sorts, aggs;
        for (size_t i = 0; i < c.crossed.size(); ++i) {
            const Step& s = c.crossed[i];
            if (i == 0 && c.origin == ConjunctOrigin::JoinCondition) continue;
            switch (s.op) {
                case LogicalOperatorType::LogicalJoin:      joins.push_back(s.id); break;
                case LogicalOperatorType::LogicalProject:   projects.push_back(s.id); break;
                case LogicalOperatorType::LogicalSort:      sorts.push_back(s.id); break;
                case LogicalOperatorType::LogicalAggregate: aggs.push_back(s.id); break;
                default: break;
            }
        }

        if (c.origin == ConjunctOrigin::JoinCondition) {
            const Step& first = c.crossed.front();
            r << " It was part of the ON condition of inner join #" << first.id
              << " but uses only the join's " << (first.side == Side::Left ? "left" : "right")
              << " input. For an inner join, R ⋈_{θ∧p} S ≡ "
              << (first.side == Side::Left ? "σ_p(R) ⋈_θ S"
                                           : "R ⋈_θ σ_p(S)")
              << ", so it becomes a filter on that input.";
        }
        if (!projects.empty()) {
            r << " Projection " << idList(projects)
              << " passes these columns through unchanged, so filtering before or after it "
                 "keeps exactly the same rows.";
        }
        if (!sorts.empty()) {
            r << " Sort " << idList(sorts)
              << " changes only the order of rows, not which rows exist, so the filter "
                 "commutes with it.";
        }
        if (!aggs.empty()) {
            r << " Every column it uses is a grouping key of aggregate " << idList(aggs)
              << ", so removing rows before grouping removes exactly the groups it would "
                 "remove afterwards.";
        }
        if (!joins.empty()) {
            r << " An inner join is a filtered cross product, so a predicate on one input "
                 "can be applied to that input before joining without changing the result "
                 "(σ_p(R ⋈ S) ≡ R ⋈ σ_p(S)); it moved below join"
              << (joins.size() > 1 ? "s " : " ") << idList(joins) << ".";
        }

        std::vector<std::string> benefits;
        if (!joins.empty()) benefits.push_back("the join");
        if (!aggs.empty())  benefits.push_back("the aggregation");
        if (!sorts.empty()) benefits.push_back("the sort");
        if (!benefits.empty()) {
            r << " Filtering earlier means fewer rows flow into ";
            for (size_t i = 0; i < benefits.size(); ++i) {
                if (i) r << (i + 1 == benefits.size() ? " and " : ", ");
                r << benefits[i];
            }
            r << ".";
        }
        return r.str();
    }

    void emitPushed(const Conjunct& c, NodeId filterId, const PlanNode& target) {
        const std::string pred = boundExpressionToString(*c.expr);
        OptimizationEvent e;
        e.ruleName  = kRuleName;
        e.outcome   = EventOutcome::Pushed;
        e.predicate = pred;
        e.fromNode  = c.source;
        e.toNode    = target.id;
        e.affectedNodes.push_back(filterId);
        for (const Step& s : c.crossed) e.affectedNodes.push_back(s.id);
        e.affectedNodes.push_back(target.id);
        e.before = "`" + pred + "` evaluated in " + origin(c);
        e.after  = "`" + pred + "` evaluated in LogicalFilter #" + std::to_string(filterId) +
                   ", directly above " + target.label() + " #" + std::to_string(target.id);
        e.reason = pushedReason(c, pred);
        ctx_.events.push_back(std::move(e));
        changed_ = true;
    }

    void emitMergedIntoJoin(const Conjunct& c, const PlanNode& join) {
        const std::string pred = boundExpressionToString(*c.expr);
        OptimizationEvent e;
        e.ruleName  = kRuleName;
        e.outcome   = EventOutcome::MergedIntoJoin;
        e.predicate = pred;
        e.fromNode  = c.source;
        e.toNode    = join.id;
        e.affectedNodes.push_back(c.source);
        for (const Step& s : c.crossed) e.affectedNodes.push_back(s.id);
        e.affectedNodes.push_back(join.id);
        e.before = "`" + pred + "` evaluated in " + origin(c);
        e.after  = "`" + pred + "` is part of the join condition of LogicalJoin #" +
                   std::to_string(join.id);
        std::ostringstream r;
        r << "Predicate `" << pred << "` uses columns of "
          << describeRelations(c.expr->relations)
          << ", so neither input of join #" << join.id
          << " can evaluate it alone and it cannot be pushed further down.";
        std::vector<NodeId> joinsCrossed;
        for (const Step& s : c.crossed) {
            if (s.op == LogicalOperatorType::LogicalJoin) joinsCrossed.push_back(s.id);
        }
        if (!joinsCrossed.empty()) {
            r << " (It first moved below join" << (joinsCrossed.size() > 1 ? "s " : " ")
              << idList(joinsCrossed) << ", one of whose inputs contains all of those "
                 "relations.)";
        }
        r << " Because the join "
             "is INNER, a filter directly above it is equivalent to an extra join condition "
             "(σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S). As part of "
             "the join it rejects non-matching pairs as they are formed instead of after "
             "they have been produced.";
        e.reason = r.str();
        ctx_.events.push_back(std::move(e));
        changed_ = true;
    }

    void emitBlocked(const Conjunct& c, NodeId filterId) {
        const std::string pred = boundExpressionToString(*c.expr);
        OptimizationEvent e;
        e.ruleName  = kRuleName;
        e.outcome   = EventOutcome::Blocked;
        e.predicate = pred;
        e.fromNode  = c.source;
        e.toNode    = c.blockedAt;
        e.affectedNodes = {filterId, c.blockedAt};
        const auto opIt = blockedAtOp_.find(c.blockedAt);
        const std::string at = opIt != blockedAtOp_.end()
                                   ? nodeRef(opIt->second, c.blockedAt)
                                   : "#" + std::to_string(c.blockedAt);
        e.before = "`" + pred + "` evaluated in " + origin(c);
        e.after  = "`" + pred + "` stays in LogicalFilter #" + std::to_string(filterId) +
                   ", above " + at;
        e.reason = "Predicate `" + pred + "` cannot move below " + at + ": " +
                   c.blockedReason + ".";
        ctx_.events.push_back(std::move(e));
    }

    void emitFiltersMerged(const std::vector<NodeId>& sources, NodeId into,
                           const PlanNode& target) {
        OptimizationEvent e;
        e.ruleName = kRuleName;
        e.outcome  = EventOutcome::FiltersMerged;
        e.fromNode = sources.front();
        e.toNode   = target.id;
        e.affectedNodes = sources;
        e.affectedNodes.push_back(target.id);
        e.before = "Filters " + idList(sources) + " each evaluated separately";
        e.after  = "one LogicalFilter #" + std::to_string(into) + " directly above " +
                   target.label() + " #" + std::to_string(target.id);
        e.reason = "Filters " + idList(sources) + " now apply to the same input, " +
                   target.label() + ". Consecutive selections compose into one: "
                   "σ_p(σ_q(R)) ≡ σ_{q∧p}(R), so they are "
                   "combined into a single filter #" + std::to_string(into) + ".";
        ctx_.events.push_back(std::move(e));
        changed_ = true;
    }

    struct SourceFilter {
        BoundExprPtr original;
        size_t       conjunctCount = 0;
    };

    RuleContext&                          ctx_;
    std::map<NodeId, SourceFilter>        sources_;
    std::set<NodeId>                      usedIds_;
    std::map<NodeId, LogicalOperatorType> blockedAtOp_;
    bool                                  changed_ = false;
};

}  // namespace

RuleResult PredicatePushdown::apply(PlanNodePtr root, RuleContext& ctx) const {
    PushdownPass pass(ctx);
    RuleResult result;
    result.root    = pass.visit(std::move(root), {});
    result.changed = pass.changed();
    return result;
}

}  // namespace qpe
