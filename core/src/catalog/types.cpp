#include "types.hpp"

namespace qpe {

const char* toString(DataType t) {
    switch (t) {
        case DataType::Unknown: return "UNKNOWN";
        case DataType::Integer: return "INTEGER";
        case DataType::Float:   return "FLOAT";
        case DataType::Boolean: return "BOOLEAN";
        case DataType::String:  return "STRING";
    }
    return "UNKNOWN";
}

bool isNumeric(DataType t) {
    return t == DataType::Integer || t == DataType::Float;
}

DataType arithmeticResultType(DataType lhs, DataType rhs) {
    if (!isNumeric(lhs) || !isNumeric(rhs)) return DataType::Unknown;
    if (lhs == DataType::Float || rhs == DataType::Float) return DataType::Float;
    return DataType::Integer;
}

}  // namespace qpe
