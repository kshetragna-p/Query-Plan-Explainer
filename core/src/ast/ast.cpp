#include "ast.hpp"

namespace qpe {

const char* toString(JoinType t) {
    switch (t) {
        case JoinType::Inner:      return "INNER";
        case JoinType::LeftOuter:  return "LEFT OUTER";
        case JoinType::RightOuter: return "RIGHT OUTER";
        case JoinType::FullOuter:  return "FULL OUTER";
        case JoinType::Cross:      return "CROSS";
    }
    return "UNKNOWN";
}

const char* toString(SortDirection d) {
    switch (d) {
        case SortDirection::Ascending:  return "ASC";
        case SortDirection::Descending: return "DESC";
    }
    return "ASC";
}

}  // namespace qpe
