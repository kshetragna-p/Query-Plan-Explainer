#include "join_graph.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace qpe {

void JoinGraph::addRelation(JoinRelation relation) {
    relations_.push_back(std::move(relation));
}

void JoinGraph::addCondition(JoinCondition condition) {
    conditions_.push_back(std::move(condition));
}

RelationSet JoinGraph::allRelations() const {
    RelationSet all = 0;
    for (const auto& r : relations_) all |= r.set();
    return all;
}

const JoinRelation* JoinGraph::find(RelationId id) const {
    for (const auto& r : relations_) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

std::vector<JoinEdge> JoinGraph::edges() const {
    // A condition over k relations connects every pair among them: that is what
    // makes the graph the right connectivity structure even for hyper-edges.
    std::vector<JoinEdge> out;
    for (const auto& c : conditions_) {
        std::vector<RelationId> ids;
        for (const auto& r : relations_) {
            if (relationSetContains(c.relations, r.id)) ids.push_back(r.id);
        }
        for (size_t i = 0; i < ids.size(); ++i) {
            for (size_t j = i + 1; j < ids.size(); ++j) {
                const std::string rendered = boundExpressionToString(*c.expression);
                auto existing = std::find_if(out.begin(), out.end(), [&](const JoinEdge& e) {
                    return e.a == ids[i] && e.b == ids[j];
                });
                if (existing == out.end()) {
                    out.push_back(JoinEdge{ids[i], ids[j], {rendered}});
                } else if (std::find(existing->conditions.begin(), existing->conditions.end(),
                                     rendered) == existing->conditions.end()) {
                    existing->conditions.push_back(rendered);
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const JoinEdge& x, const JoinEdge& y) {
        return x.a != y.a ? x.a < y.a : x.b < y.b;
    });
    return out;
}

RelationSet JoinGraph::connectedComponentOf(RelationId start) const {
    RelationSet reached = relationSetOf(start);
    bool grew = true;
    while (grew) {
        grew = false;
        for (const auto& c : conditions_) {
            // A condition pulls all of its relations into the component as soon
            // as any one of them is already in it.
            if ((c.relations & reached) != 0 && (c.relations & ~reached) != 0) {
                reached |= c.relations;
                grew = true;
            }
        }
    }
    return reached & allRelations();
}

bool JoinGraph::isConnected() const {
    if (relations_.size() <= 1) return true;
    return connectedComponentOf(relations_.front().id) == allRelations();
}

std::vector<const JoinCondition*> JoinGraph::connectingConditions(RelationSet left,
                                                                 RelationSet right) const {
    std::vector<const JoinCondition*> out;
    for (const auto& c : conditions_) {
        if (c.connects(left, right)) out.push_back(&c);
    }
    return out;
}

std::string JoinGraph::render() const {
    std::ostringstream s;
    s << "Relations:\n";
    for (const auto& r : relations_) {
        s << "  R" << r.id << "  " << r.label() << "\n";
    }
    const auto e = edges();
    s << "Join edges:\n";
    if (e.empty()) {
        s << "  (none — the join graph is disconnected; any join of these "
             "relations is a Cartesian product)\n";
    }
    for (const auto& edge : e) {
        const JoinRelation* a = find(edge.a);
        const JoinRelation* b = find(edge.b);
        s << "  " << (a ? a->alias : "?") << " <-> " << (b ? b->alias : "?") << "   ";
        for (size_t i = 0; i < edge.conditions.size(); ++i) {
            if (i) s << " AND ";
            s << edge.conditions[i];
        }
        s << "\n";
    }
    return s.str();
}

std::string describeRelationSet(const JoinGraph& graph, RelationSet set) {
    std::ostringstream s;
    s << "{";
    bool first = true;
    for (const auto& r : graph.relations()) {
        if (!relationSetContains(set, r.id)) continue;
        if (!first) s << ", ";
        s << r.alias;
        first = false;
    }
    s << "}";
    return s.str();
}

}  // namespace qpe
