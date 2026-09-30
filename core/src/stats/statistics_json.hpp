#pragma once
#include <string>

#include "../common/result.hpp"
#include "statistics.hpp"

namespace qpe {

/// Load statistics from JSON text.
///
/// Schema:
/// ```json
/// {
///   "tables": {
///     "users": {
///       "rowCount": 100000,
///       "pageCount": 1000,
///       "columns": {
///         "id":  { "distinctValues": 100000, "nullFraction": 0 },
///         "age": { "distinctValues": 73, "min": 18, "max": 90 }
///       }
///     }
///   }
/// }
/// ```
///
/// Every field except the table name is optional, and an absent field stays
/// absent — it is never filled with a default at load time. Defaulting is the
/// *estimator's* job, and it must know that it is defaulting so it can mark the
/// estimate's confidence. A loader that quietly substituted 1000 rows for a
/// missing `rowCount` would destroy that distinction before anyone could act on
/// it.
///
/// Validated on load, each as an error rather than a silent clamp:
///   - `rowCount`, `pageCount`, `distinctValues` must be >= 0
///   - `nullFraction` must be in [0, 1]
///   - `min` must be <= `max`, and both must be present or both absent
///
/// `min`/`max` also accept the longer spellings `minimumValue` / `maximumValue`.
Result<DatabaseStatistics> parseStatisticsJson(const std::string& text);

/// Serialize statistics back to JSON, in the same schema `parseStatisticsJson`
/// reads. Round-tripping is a test: parse(write(x)) == x.
std::string writeStatisticsJson(const DatabaseStatistics& stats, bool pretty = true);

}  // namespace qpe
