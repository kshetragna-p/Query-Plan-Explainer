#include "join_pushdown_policy.hpp"

namespace qpe {

JoinPushdownPolicy pushdownPolicyFor(JoinType type) {
    JoinPushdownPolicy p;
    switch (type) {
        case JoinType::Inner:
            // An inner join is a filtered cross product, R ⋈_θ S = σ_θ(R × S),
            // and selections over a product commute freely. Every move is legal:
            //   σ_p(R ⋈_θ S) ≡ σ_p(R) ⋈_θ S        p uses only R
            //   σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S         p uses both
            //   R ⋈_{θ∧p} S  ≡ σ_p(R) ⋈_θ S        p (from ON) uses only R
            p.whereToLeft = p.whereToRight = true;
            p.whereIntoCondition = true;
            p.onToLeft = p.onToRight = true;
            break;
        case JoinType::LeftOuter:
        case JoinType::RightOuter:
        case JoinType::FullOuter:
        case JoinType::Cross:
            // Deliberately all false until the outer-join milestone fills in the
            // four-case table. CROSS is listed here too: it never reaches the
            // optimizer today, and treating it as INNER needs a decision about
            // whether predicates may create a join condition where none existed.
            break;
    }
    return p;
}

}  // namespace qpe
