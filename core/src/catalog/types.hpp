#pragma once
#include <string>

namespace qpe {

/// Column data types.
///
/// Deliberately small and closed. A real database has dozens; we have the four
/// the cost model will actually reason about (Milestone 6) plus Unknown for
/// expressions we cannot type yet. Extending this list is a one-line change
/// plus the compiler pointing at every switch, thanks to -Werror=switch.
enum class DataType {
    Unknown,
    Integer,
    Float,
    Boolean,
    String,
};

const char* toString(DataType t);

/// True for Integer and Float. Used by type inference for arithmetic.
bool isNumeric(DataType t);

/// Result type of a binary arithmetic operation, following the usual widening
/// rule: Integer op Integer -> Integer, anything with a Float -> Float.
/// Returns Unknown when the operands are not both numeric, which the binder
/// reports as a type error rather than guessing.
DataType arithmeticResultType(DataType lhs, DataType rhs);

}  // namespace qpe
