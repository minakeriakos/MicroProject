#ifndef TOMASULO_SIM_INTERNAL_H
#define TOMASULO_SIM_INTERNAL_H

#include "sim.h"

struct PipelineState;

struct SimState {
    SimConfig config;
    Instruction *program;
    size_t program_count;
    Pc next_issue_pc;
    InstructionId next_id;
    SimInitialState initial;
    uint8_t *initial_bytes;
    Memory *memory;
    CycleSnapshot snapshot;
    QueueEntryView *queue;
    SlotView *slots;
    size_t slot_count;
    size_t integer_start;
    Cycle *eligible_cycle;
    bool *occupied_at_start;
    CycleEvent *events;
    size_t event_capacity;
    CacheLineView *cache;
    Value *pending_results;
    BranchUnit *branch;           /* P4: per-PC counters, pending branch, held entries */
    HeldEntry *held_scratch;      /* P4: slot_count entries for recovery results */
    bool branch_ready;            /* A branch finished executing last cycle. */
    bool branch_taken;            /* Its actual direction. */
    size_t branch_slot;           /* Station holding the unresolved branch. */
    bool failed;
    struct PipelineState *pipeline;   /* P5: private to pipeline.c */
};

void sim_error(SimError *error, size_t line, const char *message);
bool sim_event(SimState *sim, CycleEvent event);
SimStepResult tomasulo_advance(SimState *sim, SimError *error);
SimStepResult pipeline_advance(SimState *sim, SimError *error);
void pipeline_destroy(SimState *sim);

#endif