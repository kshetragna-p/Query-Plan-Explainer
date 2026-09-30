#include "optimization_event.hpp"

namespace qpe {

const char* toString(EventOutcome o) {
    switch (o) {
        case EventOutcome::Pushed:         return "Pushed";
        case EventOutcome::MergedIntoJoin: return "MergedIntoJoin";
        case EventOutcome::FiltersMerged:  return "FiltersMerged";
        case EventOutcome::ColumnsPruned:  return "ColumnsPruned";
        case EventOutcome::JoinReordered:  return "JoinReordered";
        case EventOutcome::PhysicalOperatorSelected: return "PhysicalOperatorSelected";
        case EventOutcome::Blocked:        return "Blocked";
    }
    return "Unknown";
}

}  // namespace qpe
