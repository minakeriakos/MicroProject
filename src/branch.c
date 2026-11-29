#include "branch.h"

BranchPrediction branch_predict(BranchCounter counter, InstructionId id,
                                Pc pc, Pc target, Pc fallthrough)
{
    bool taken = counter >= BR_WEAKLY_TAKEN;
    return (BranchPrediction){
        .id = id, .pc = pc, .target = target, .fallthrough = fallthrough,
        .predicted_next = taken ? target : fallthrough, .predicted_taken = taken
    };
}

BranchResolution branch_resolve(BranchCounter counter,
                                const BranchPrediction *prediction, bool actual_taken)
{
    BranchCounter updated = counter;
    if (actual_taken && counter < BR_STRONGLY_TAKEN) {
        updated = (BranchCounter)(counter + 1);
    } else if (!actual_taken && counter > BR_STRONGLY_NOT_TAKEN) {
        updated = (BranchCounter)(counter - 1);
    }
    Pc next = actual_taken ? prediction->target : prediction->fallthrough;
    return (BranchResolution){
        .branch_id = prediction->id, .correct_next = next, .actual_taken = actual_taken,
        .mispredicted = actual_taken != prediction->predicted_taken,
        .redirect = next != prediction->predicted_next, .updated_counter = updated
    };
}
