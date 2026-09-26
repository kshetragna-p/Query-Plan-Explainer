#include "required_columns.hpp"

#include "predicate_utils.hpp"

namespace qpe {

void RequiredColumns::addExpression(const BoundExpression& expr, const std::string& reason) {
    std::vector<const BoundExpression*> refs;
    collectColumnRefs(expr, refs);
    for (const BoundExpression* r : refs) add(r->relation, r->columnIndex, reason);
}

void RequiredColumns::addExpressions(const std::vector<BoundExprPtr>& exprs,
                                     const std::string& reason) {
    for (const auto& e : exprs) addExpression(*e, reason);
}

RequiredColumns RequiredColumns::restrictedTo(RelationSet set) const {
    RequiredColumns out;
    for (const auto& kv : columns_) {
        if (relationSetContains(set, kv.first.first)) out.columns_.emplace(kv.first, kv.second);
    }
    return out;
}

std::string RequiredColumns::reasonFor(RelationId relation, uint32_t columnIndex) const {
    auto it = columns_.find(Key{relation, columnIndex});
    return it == columns_.end() ? std::string() : it->second;
}

}  // namespace qpe
