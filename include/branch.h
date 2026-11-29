#ifndef TOMASULO_BRANCH_H
#define TOMASULO_BRANCH_H

#include "isa.h"

typedef enum {
    BR_STRONGLY_NOT_TAKEN, BR_WEAKLY_NOT_TAKEN,
    BR_WEAKLY_TAKEN, BR_STRONGLY_TAKEN
} BranchCounter;

typedef struct {
    InstructionId id;
    Pc pc;
    Pc target;
    Pc fallthrough;
    Pc predicted_next;
    bool predicted_taken;
} BranchPrediction;

typedef struct {
    InstructionId branch_id;
    Pc correct_next;
    bool actual_taken;
    bool mispredicted;
    bool redirect;
    BranchCounter updated_counter;
} BranchResolution;

/* Pure functions. The scheduler owns the counter table and held entries. */
BranchPrediction branch_predict(BranchCounter counter, InstructionId id,
                                Pc pc, Pc target, Pc fallthrough);
BranchResolution branch_resolve(BranchCounter counter,
                                const BranchPrediction *prediction, bool actual_taken);

#endif
