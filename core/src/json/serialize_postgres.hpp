#pragma once
#include <string>
#include <vector>

#include "../compare/plan_comparison.hpp"
#include "../db/database.hpp"
#include "../db/postgres_plan.hpp"
#include "../db/postgres_statistics.hpp"
#include "../db/sql_policy.hpp"
#include "json_writer.hpp"

namespace qpe {

/// JSON for everything on the PostgreSQL side of the boundary.
///
/// ### Why this file exists (the Milestone 8 gap)
///
/// Milestone 7 gave `qpe-pg` seven commands and rendered every one of them as text for
/// a human to read. That was the right output for a developer at a terminal and the
/// wrong output for a browser: a UI that had to scrape `renderOperatorTable()` would
/// re-derive, in TypeScript, facts the C++ side already knows — which is precisely the
/// duplication Milestone 8's brief forbids.
///
/// So the text renderers stay (they are still what a terminal wants) and these
/// functions sit beside them. Both read the same structs; neither is derived from the
/// other.
///
/// ### Why it is free functions in `json/` rather than methods on the types
///
/// The same reason as every other serializer here, from Milestone 2 onward: no
/// `PostgresPlanNode::toJson()`, no JSON header included by a `db/` header. The types
/// do not know the wire format exists, so changing the format touches one file. It is
/// also what keeps `core/src/db/` free of any dependency on `core/src/json/`.
///
/// ### The one rule these serializers enforce
///
/// A `Measurement` is written as an object carrying its `source` and `unit` —
/// never as a bare number. A frontend that wants to divide two of them has to read two
/// `value` fields out of two objects whose units it can see differ, which is the same
/// obstacle the C++ type puts in the way of `ourCost / postgresCost`. There is no
/// field anywhere in this output holding a ratio between our cost units and
/// PostgreSQL's, because no such quantity exists.

// ------------------------------------------------------------------- primitives --

/// A measurement, with its provenance attached. Never a bare number.
void serializeMeasurement(JsonWriter& w, const Measurement& m);

/// Writes `key: {measurement}` when present, and `key: null` when not. A UI must be
/// able to tell "PostgreSQL did not report this" from "it reported zero".
void serializeOptionalMeasurement(JsonWriter& w, const char* key,
                                  const std::optional<Measurement>& m);

/// The error model from §3 of the Milestone 7 report.
///
/// `includeDatabaseMessage` defaults to false: PostgreSQL's own text can carry a schema
/// name, a function body or the text of an internal query, none of which a browser
/// needs. The server-side API passes false; `qpe-pg --json`, which runs on the trusted
/// side for a developer, passes true.
void serializeDatabaseError(JsonWriter& w, const DatabaseError& e,
                            bool includeDatabaseMessage = false);

/// The read-only gate's verdict, in the same shape `qpe_check_policy` emits, so a
/// frontend has one type for both.
void serializePolicyVerdict(JsonWriter& w, const PolicyVerdict& v);

// ------------------------------------------------------------------ query result --

/// Columns, rows and the client-measured round trip.
///
/// Null is written as JSON null rather than as an empty string: a text column holding
/// `''` and a NULL are different values, and a UI that showed them the same way would
/// be lying about the data.
void serializeQueryResult(JsonWriter& w, const QueryResult& result);

// -------------------------------------------------------------- PostgreSQL plan --

void serializePostgresPlanNode(JsonWriter& w, const PostgresPlanNode& node);
void serializePostgresPlan(JsonWriter& w, const PostgresPlan& plan);

/// `includeRawJson` embeds PostgreSQL's own EXPLAIN document as a string. Useful for a
/// developer, large enough that the server API leaves it out by default.
std::string postgresPlanToJson(const PostgresPlan& plan, bool pretty = true,
                               bool includeRawJson = false);

// --------------------------------------------------------------------- statistics --

/// What was imported, what was defaulted, and which statistic came from where.
void serializeStatisticsImportReport(JsonWriter& w, const StatisticsImportReport& report);

// --------------------------------------------------------------------- comparison --

void serializeOperatorComparison(JsonWriter& w, const OperatorComparison& c);

/// The whole comparison, including our physical plan and PostgreSQL's parsed plan, so
/// one request gives a UI everything it needs to draw both trees side by side.
void serializePlanComparison(JsonWriter& w, const PlanComparison& comparison);

std::string planComparisonToJson(const PlanComparison& comparison, bool pretty = true);

}  // namespace qpe
