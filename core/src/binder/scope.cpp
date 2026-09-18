#include "scope.hpp"

#include <utility>

namespace qpe {

bool Scope::addRelation(BoundRelation relation) {
    for (const auto& r : relations_) {
        if (r.alias == relation.alias) return false;  // duplicate alias
    }
    relations_.push_back(std::move(relation));
    return true;
}

bool Scope::hasQualifier(const std::string& qualifier) const {
    for (const auto& r : relations_) {
        if (r.alias == qualifier) return true;
    }
    return false;
}

Scope::Resolution Scope::resolveQualified(const std::string& qualifier,
                                          const std::string& column) const {
    Resolution out;
    for (const auto& r : relations_) {
        if (r.alias != qualifier) continue;
        const auto idx = r.definition->indexOf(column);
        if (!idx.has_value()) {
            out.status = Status::NotFound;
            return out;
        }
        const CatalogColumn& c = r.definition->columns[*idx];
        out.status      = Status::Resolved;
        out.relation    = r.id;
        out.columnIndex = *idx;
        out.type        = c.type;
        out.nullable    = c.nullable;
        out.columnName  = c.name;
        out.qualifier   = r.alias;
        return out;
    }
    // Qualifier matched no relation.
    out.status = Status::NotFound;
    return out;
}

Scope::Resolution Scope::resolveUnqualified(const std::string& column) const {
    Resolution out;
    int matches = 0;

    for (const auto& r : relations_) {
        const auto idx = r.definition->indexOf(column);
        if (!idx.has_value()) continue;

        matches++;
        out.candidates.push_back(r.alias + "." + column);

        if (matches == 1) {
            const CatalogColumn& c = r.definition->columns[*idx];
            out.relation    = r.id;
            out.columnIndex = *idx;
            out.type        = c.type;
            out.nullable    = c.nullable;
            out.columnName  = c.name;
            out.qualifier   = r.alias;
        }
    }

    if (matches == 0) out.status = Status::NotFound;
    else if (matches > 1) out.status = Status::Ambiguous;
    else out.status = Status::Resolved;
    return out;
}

std::vector<SchemaColumn> Scope::allColumns() const {
    std::vector<SchemaColumn> out;
    for (const auto& r : relations_) {
        for (size_t i = 0; i < r.definition->columns.size(); ++i) {
            const CatalogColumn& c = r.definition->columns[i];
            SchemaColumn sc;
            sc.relation    = r.id;
            sc.columnIndex = static_cast<uint32_t>(i);
            sc.name        = c.name;
            sc.qualifier   = r.alias;
            sc.type        = c.type;
            sc.nullable    = c.nullable;
            out.push_back(std::move(sc));
        }
    }
    return out;
}

}  // namespace qpe
