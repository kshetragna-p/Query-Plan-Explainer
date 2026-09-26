#pragma once
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"

namespace qpe {

/// The set of base columns some part of a plan needs, with a reason per column.
///
/// A column is identified by (RelationId, columnIndex) — never by name, which is
/// ambiguous in a self-join where both sides have `amount`.
///
/// The reason exists so pruning can explain itself: "`u.id` is kept because the
/// join condition of #3 needs it" is a much better explanation than a bare list
/// of surviving columns. The first reason recorded for a column wins, which
/// makes explanations deterministic.
class RequiredColumns {
public:
    using Key = std::pair<RelationId, uint32_t>;

    void add(RelationId relation, uint32_t columnIndex, const std::string& reason) {
        columns_.emplace(Key{relation, columnIndex}, reason);
    }

    /// Add every column an expression reads.
    void addExpression(const BoundExpression& expr, const std::string& reason);

    /// Add every column a list of expressions reads.
    void addExpressions(const std::vector<BoundExprPtr>& exprs, const std::string& reason);

    void merge(const RequiredColumns& other) {
        for (const auto& kv : other.columns_) columns_.emplace(kv.first, kv.second);
    }

    bool contains(RelationId relation, uint32_t columnIndex) const {
        return columns_.count(Key{relation, columnIndex}) != 0;
    }

    /// Only the columns belonging to relations in `set` — used to split a join's
    /// requirement between its two inputs.
    RequiredColumns restrictedTo(RelationSet set) const;

    std::string reasonFor(RelationId relation, uint32_t columnIndex) const;

    size_t size() const { return columns_.size(); }
    bool   empty() const { return columns_.empty(); }
    const std::map<Key, std::string>& all() const { return columns_; }

private:
    std::map<Key, std::string> columns_;
};

}  // namespace qpe
