#include "operators.hpp"

namespace qpe {

const char* toString(RelationalOperator op) {
    switch (op) {
        case RelationalOperator::TableScan:  return "TableScan";
        case RelationalOperator::Selection:  return "Selection";
        case RelationalOperator::Projection: return "Projection";
        case RelationalOperator::Join:       return "Join";
        case RelationalOperator::Aggregate:  return "Aggregate";
        case RelationalOperator::Sort:       return "Sort";
        case RelationalOperator::Limit:      return "Limit";
    }
    return "Unknown";
}

const char* symbolOf(RelationalOperator op) {
    switch (op) {
        case RelationalOperator::TableScan:  return "";
        case RelationalOperator::Selection:  return "σ";  // σ
        case RelationalOperator::Projection: return "π";  // π
        case RelationalOperator::Join:       return "⋈";  // ⋈
        case RelationalOperator::Aggregate:  return "γ";  // γ
        case RelationalOperator::Sort:       return "τ";  // τ
        case RelationalOperator::Limit:      return "limit";
    }
    return "";
}

}  // namespace qpe
