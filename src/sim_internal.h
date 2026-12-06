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
    SlotView slot;
    CycleEvent events[4];          /* Starter only. Size from capacity when adding slots. */
    CacheLineView *cache;
    Value pending_result;
    bool failed;
    struct PipelineState *pipeline;   /* P5: private to pipeline.c */
};

void sim_error(SimError *error, size_t line, const char *message);
void sim_event(SimState *sim, CycleEventKind kind);
SimStepResult tomasulo_advance(SimState *sim, SimError *error);
SimStepResult pipeline_advance(SimState *sim, SimError *error);
void pipeline_destroy(SimState *sim);

#endif