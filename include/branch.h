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


/* ---------------------------------------------------------------------------
 * Branch unit (P4): per-static-branch counter table, the single unresolved
 * branch, and the held wrong-path slots. The scheduler (P2) owns one unit.
 *
 * Recovery approach:
 *   - One counter per branch PC, all starting at the configured state.
 *   - At most one branch is unresolved. branch_unit_issue predicts and records it.
 *   - Instructions behind it on the predicted path reserve held entries
 *     (branch_unit_hold). Held entries bind no operands and touch nothing.
 *   - On resolution, branch_unit_recover updates the counter and either
 *     activates the held entries (correct path, increasing ID order) or
 *     flushes them (redirect), reporting each exactly once.
 * ------------------------------------------------------------------------- */

typedef struct {
    InstructionId id;
    Pc pc;
} HeldEntry;

typedef struct BranchUnit BranchUnit;

/* program_count sizes the per-PC table. Returns NULL on allocation failure. */
BranchUnit *branch_unit_create(size_t program_count, BranchCounter initial);
void branch_unit_destroy(BranchUnit *unit);
/* Counters back to the initial state; pending branch and held entries cleared. */
void branch_unit_reset(BranchUnit *unit);

/* Counter for a static branch. Out-of-range PCs read as the initial state. */
BranchCounter branch_unit_counter(const BranchUnit *unit, Pc pc);

/* True when a younger branch must wait: one branch is already unresolved. */
bool branch_unit_busy(const BranchUnit *unit);
/* Pending branch, or NULL when none. */
const BranchPrediction *branch_unit_pending(const BranchUnit *unit);

/* Predicts with the PC's own counter and records the branch as pending.
 * Fails (false) if another branch is unresolved, id is zero or pc is out of range. */
bool branch_unit_issue(BranchUnit *unit, InstructionId id, Pc pc, Pc target,
                       Pc fallthrough, BranchPrediction *out);

/* Reserves a held slot for a predicted-path instruction. IDs must increase and
 * a branch must be pending. */
bool branch_unit_hold(BranchUnit *unit, InstructionId id, Pc pc);
size_t branch_unit_held_count(const BranchUnit *unit);
const HeldEntry *branch_unit_held_at(const BranchUnit *unit, size_t index);

/* Applies the actual outcome of the pending branch: saturating update of its
 * counter, pending cleared. Held entries are left for the caller's choice of
 * activate or flush; branch_unit_recover does both steps. */
bool branch_unit_resolve(BranchUnit *unit, bool actual_taken, BranchResolution *out);

/* Moves all held entries to out (increasing ID order) and clears them.
 * Returns how many were held; only min(count, capacity) are copied. */
size_t branch_unit_activate(BranchUnit *unit, HeldEntry *out, size_t capacity);
size_t branch_unit_flush(BranchUnit *unit, HeldEntry *out, size_t capacity);

/* Resolve, then activate held entries if the path was right or flush them on a
 * redirect. *flushed tells which happened (true = redirect and flush).
 * Returns false if no branch is pending. */
bool branch_unit_recover(BranchUnit *unit, bool actual_taken, BranchResolution *resolution,
                         HeldEntry *entries, size_t capacity, size_t *count, bool *flushed);

#endif
