#pragma once
#include "../ast/ast.hpp"

namespace qpe {

/// Which predicate moves are legal across a join of a given type.
///
/// This table is the extension point for outer joins. The pushdown rule never
/// branches on JoinType itself; it asks this policy. Supporting LEFT JOIN later
/// means filling in its row with the four-case table from the architecture
/// document (§4, Stage 6), not restructuring the rule:
///
///   | origin | target side     | INNER | LEFT OUTER (future)             |
///   |--------|-----------------|-------|---------------------------------|
///   | WHERE  | left/preserved  | yes   | yes                             |
///   | WHERE  | right/nullable  | yes   | no (unless null-rejecting →     |
///   |        |                 |       |     convert to INNER first)     |
///   | ON     | left/preserved  | yes   | no                              |
///   | ON     | right/nullable  | yes   | yes                             |
///
/// Today only INNER is reachable from SQL (the parser rejects outer joins), and
/// every other type returns the all-false policy: the rule leaves such a join
/// completely alone. Conservative is correct: not optimizing is never wrong.
struct JoinPushdownPolicy {
    bool whereToLeft  = false;   ///< WHERE conjunct using only left columns may go left
    bool whereToRight = false;   ///< ... only right columns may go right
    bool whereIntoCondition = false;  ///< conjunct using both may join the ON condition
    bool onToLeft     = false;   ///< ON conjunct using only left columns may go left
    bool onToRight    = false;   ///< ON conjunct using only right columns may go right
};

JoinPushdownPolicy pushdownPolicyFor(JoinType type);

}  // namespace qpe
