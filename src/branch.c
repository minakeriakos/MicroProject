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

#include <stdlib.h>

struct BranchUnit {
    BranchCounter initial;
    BranchCounter *counters;
    size_t counter_count;
    bool has_pending;
    BranchPrediction pending;
    HeldEntry *held;
    size_t held_count;
    size_t held_capacity;
};

BranchUnit *branch_unit_create(size_t program_count, BranchCounter initial)
{
    BranchUnit *unit = calloc(1, sizeof *unit);
    if (!unit) return NULL;
    unit->initial = initial;
    unit->counter_count = program_count;
    if (program_count > 0) {
        unit->counters = malloc(program_count * sizeof *unit->counters);
        if (!unit->counters) { free(unit); return NULL; }
    }
    branch_unit_reset(unit);
    return unit;
}

void branch_unit_destroy(BranchUnit *unit)
{
    if (!unit) return;
    free(unit->counters);
    free(unit->held);
    free(unit);
}

void branch_unit_reset(BranchUnit *unit)
{
    if (!unit) return;
    for (size_t i = 0; i < unit->counter_count; i++) unit->counters[i] = unit->initial;
    unit->has_pending = false;
    unit->pending = (BranchPrediction){0};
    unit->held_count = 0;
}

BranchCounter branch_unit_counter(const BranchUnit *unit, Pc pc)
{
    if (!unit) return BR_WEAKLY_NOT_TAKEN;
    return pc < unit->counter_count ? unit->counters[pc] : unit->initial;
}

bool branch_unit_busy(const BranchUnit *unit) { return unit && unit->has_pending; }

const BranchPrediction *branch_unit_pending(const BranchUnit *unit)
{
    return unit && unit->has_pending ? &unit->pending : NULL;
}

bool branch_unit_issue(BranchUnit *unit, InstructionId id, Pc pc, Pc target,
                       Pc fallthrough, BranchPrediction *out)
{
    if (!unit || unit->has_pending || id == NO_INSTRUCTION_ID || pc >= unit->counter_count) return false;
    unit->pending = branch_predict(unit->counters[pc], id, pc, target, fallthrough);
    unit->has_pending = true;
    unit->held_count = 0;
    if (out) *out = unit->pending;
    return true;
}

bool branch_unit_hold(BranchUnit *unit, InstructionId id, Pc pc)
{
    if (!unit || !unit->has_pending || id <= unit->pending.id) return false;
    if (unit->held_count > 0 && id <= unit->held[unit->held_count - 1].id) return false;
    if (unit->held_count == unit->held_capacity) {
        size_t capacity = unit->held_capacity ? unit->held_capacity * 2 : 8;
        HeldEntry *grown = realloc(unit->held, capacity * sizeof *grown);
        if (!grown) return false;
        unit->held = grown;
        unit->held_capacity = capacity;
    }
    unit->held[unit->held_count++] = (HeldEntry){.id = id, .pc = pc};
    return true;
}

size_t branch_unit_held_count(const BranchUnit *unit) { return unit ? unit->held_count : 0; }

const HeldEntry *branch_unit_held_at(const BranchUnit *unit, size_t index)
{
    return unit && index < unit->held_count ? &unit->held[index] : NULL;
}

bool branch_unit_resolve(BranchUnit *unit, bool actual_taken, BranchResolution *out)
{
    if (!unit || !unit->has_pending) return false;
    BranchResolution resolution = branch_resolve(unit->counters[unit->pending.pc],
                                                 &unit->pending, actual_taken);
    unit->counters[unit->pending.pc] = resolution.updated_counter;
    unit->has_pending = false;
    if (out) *out = resolution;
    return true;
}

static size_t drain_held(BranchUnit *unit, HeldEntry *out, size_t capacity)
{
    if (!unit) return 0;
    size_t count = unit->held_count;
    for (size_t i = 0; out && i < count && i < capacity; i++) out[i] = unit->held[i];
    unit->held_count = 0;
    return count;
}

size_t branch_unit_activate(BranchUnit *unit, HeldEntry *out, size_t capacity)
{
    return drain_held(unit, out, capacity);
}

size_t branch_unit_flush(BranchUnit *unit, HeldEntry *out, size_t capacity)
{
    return drain_held(unit, out, capacity);
}

bool branch_unit_recover(BranchUnit *unit, bool actual_taken, BranchResolution *resolution,
                         HeldEntry *entries, size_t capacity, size_t *count, bool *flushed)
{
    BranchResolution local;
    if (!branch_unit_resolve(unit, actual_taken, &local)) return false;
    size_t n = local.redirect ? branch_unit_flush(unit, entries, capacity)
                              : branch_unit_activate(unit, entries, capacity);
    if (resolution) *resolution = local;
    if (count) *count = n;
    if (flushed) *flushed = local.redirect;
    return true;
}
