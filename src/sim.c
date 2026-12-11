#include "sim_internal.h"
#include "starter.h"

#include <stdlib.h>
#include <string.h>

SimConfig starter_config(void)
{
    SimConfig config = {
        .mode = MODE_TOMASULO, .queue_capacity = 8,
        .memory = {.backing_bytes = 1024, .cache_bytes = 64, .block_bytes = 16,
                   .hit_latency = 1, .miss_penalty = 8},
        .initial_branch_counter = BR_WEAKLY_NOT_TAKEN
    };
    for (size_t i = 0; i < OP_COUNT; ++i) {
        config.latency[i] = 1;
    }
    for (size_t i = 0; i < UNIT_COUNT; ++i) {
        config.capacity[i] = 1;
    }
    return config;
}

static void refresh_snapshot(SimState *sim)
{
    size_t remaining = sim->program_count - sim->next_issue_pc;
    size_t count = remaining < sim->config.queue_capacity ? remaining : sim->config.queue_capacity;
    for (size_t i = 0; i < count; ++i) {
        Pc pc = sim->next_issue_pc + i;
        sim->queue[i] = (QueueEntryView){.pc = pc, .instruction = sim->program[pc]};
    }
    sim->snapshot.queue_count = count;
    if (sim->config.mode == MODE_IN_ORDER) 
    {
    sim->snapshot.next_fetch_pc = sim->next_issue_pc;
    } 
    else
    {
    sim->snapshot.next_fetch_pc = sim->next_issue_pc + count;
}
    for (size_t i = 0; i < sim->snapshot.cache_count; ++i) {
        memory_cache_line(sim->memory, i, &sim->cache[i]);
    }
    sim->snapshot.halted = remaining == 0;
    for (size_t i = 0; i < sim->slot_count; ++i) {
        if (sim->slots[i].status != SLOT_FREE) sim->snapshot.halted = false;
    }
}

static bool initialize_buffers(SimState *sim, const Program *program,
                               const SimInitialState *initial, SimError *error)
{
    for (size_t unit = 0; unit < UNIT_COUNT; ++unit) {
        if (unit == STATION_INT) sim->integer_start = sim->slot_count;
        if (sim->config.capacity[unit] > SIZE_MAX - sim->slot_count) {
            sim_error(error, 0, "Slot count overflow.");
            return false;
        }
        sim->slot_count += sim->config.capacity[unit];
    }
    if (sim->config.mode == MODE_IN_ORDER) {
        /* Regular pipeline slots represent in-flight stages, not RS capacity. */
        sim->slot_count = 0;
        for (size_t u=0;u<UNIT_COUNT;++u) {
            if (u==STATION_INT) sim->integer_start=sim->slot_count;
            if (sim->config.capacity[u] < 16) sim->config.capacity[u]=16;
            sim->slot_count+=sim->config.capacity[u];
        }
    }
    if (sim->slot_count > (SIZE_MAX - 4) / 8) {
        sim_error(error, 0, "Event capacity overflow.");
        return false;
    }
    sim->event_capacity = 8 * sim->slot_count + 4;
    sim->slots = calloc(sim->slot_count, sizeof *sim->slots);
    sim->pending_results = calloc(sim->slot_count, sizeof *sim->pending_results);
    sim->eligible_cycle = calloc(sim->slot_count, sizeof *sim->eligible_cycle);
    sim->occupied_at_start = calloc(sim->slot_count, sizeof *sim->occupied_at_start);
    sim->events = calloc(sim->event_capacity, sizeof *sim->events);
    if (!sim->slots || !sim->pending_results || !sim->eligible_cycle ||
        !sim->occupied_at_start || !sim->events) {
        sim_error(error, 0, "Could not allocate station storage.");
        return false;
    }
    sim->program_count = program_instruction_count(program);
    sim->branch = branch_unit_create(sim->program_count, sim->config.initial_branch_counter);
    sim->held_scratch = calloc(sim->slot_count, sizeof *sim->held_scratch);
    if (!sim->branch || !sim->held_scratch) {
        sim_error(error, 0, "Could not allocate branch recovery storage.");
        return false;
    }
    sim->queue = calloc(sim->config.queue_capacity, sizeof *sim->queue);
    if (sim->program_count) {
        sim->program = calloc(sim->program_count, sizeof *sim->program);
    }
    if (initial) {
        sim->initial = *initial;
        if (initial->memory_count) {
            sim->initial_bytes = malloc(initial->memory_count);
            if (sim->initial_bytes) {
                memcpy(sim->initial_bytes, initial->memory_bytes, initial->memory_count);
            }
            sim->initial.memory_bytes = sim->initial_bytes;
        }
    }
    if (!sim->queue || (sim->program_count && !sim->program) ||
        (sim->initial.memory_count && !sim->initial_bytes)) {
        sim_error(error, 0, "Could not allocate simulator storage.");
        return false;
    }
    for (size_t i = 0; i < sim->program_count; ++i) {
        sim->program[i] = *program_instruction_at(program, i);
    }
    return true;
}

SimState *sim_create(const SimConfig *config, const Program *program,
                     const SimInitialState *initial, SimError *error)
{
    if (!program || !config || !config->queue_capacity ||
        (config->mode != MODE_TOMASULO && config->mode != MODE_IN_ORDER) ||
        !config->capacity[STATION_INT] ||
        !config->latency[OP_ADDI] || !config->latency[OP_SUBI] ||
        (initial && (initial->memory_count > config->memory.backing_bytes ||
                      (initial->memory_count && !initial->memory_bytes)))) {
        sim_error(error, 0, "Invalid configuration. Use at least one integer slot and positive integer latencies.");
        return NULL;
    }
    SimState *sim = calloc(1, sizeof *sim);
    if (!sim) {
        sim_error(error, 0, "Could not allocate the simulator.");
        return NULL;
    }
    sim->config = *config;
    if (!initialize_buffers(sim, program, initial, error) || !sim_reset(sim, error)) {
        sim_destroy(sim);
        return NULL;
    }
    return sim;
}

void sim_destroy(SimState *sim)
{
    if (sim) {
        pipeline_destroy(sim);
        memory_destroy(sim->memory);
        free(sim->cache);
        free(sim->initial_bytes);
        free(sim->program);
        free(sim->queue);
        free(sim->slots);
        free(sim->pending_results);
        free(sim->eligible_cycle);
        free(sim->occupied_at_start);
        free(sim->events);
        branch_unit_destroy(sim->branch);
        free(sim->held_scratch);
        free(sim);
    }
}

bool sim_reset(SimState *sim, SimError *error)
{
    Memory *fresh = memory_create(&sim->config.memory, sim->initial.memory_bytes,
                                  sim->initial.memory_count, error);
    if (!fresh) {
        return false;
    }
    size_t line_count = memory_cache_line_count(fresh);
    CacheLineView *cache = calloc(line_count, sizeof *cache);
    if (!cache) {
        memory_destroy(fresh);
        sim_error(error, 0, "Could not allocate cache snapshots.");
        return false;
    }
    memory_destroy(sim->memory);
    free(sim->cache);
    sim->memory = fresh;
    sim->cache = cache;
    sim->next_issue_pc = 0;
    sim->next_id = 1;
    sim->failed = false;
    branch_unit_reset(sim->branch);
    sim->branch_ready = false;
    sim->branch_taken = false;
    sim->branch_slot = 0;
    size_t index = 0;
    for (size_t unit = 0; unit < UNIT_COUNT; ++unit) {
        for (size_t j = 0; j < sim->config.capacity[unit]; ++j, ++index) {
            sim->slots[index] = (SlotView){.unit = (UnitKind)unit, .slot = j,
                .status = SLOT_FREE, .pc = NO_PC};
            sim->pending_results[index] = (Value){0};
            sim->eligible_cycle[index] = 0;
            sim->occupied_at_start[index] = false;
        }
    }
    sim->snapshot = (CycleSnapshot){
        .mode = sim->config.mode, .queue = sim->queue, .slots = sim->slots, .slot_count = sim->slot_count,
        .cache = sim->cache, .cache_count = line_count,
        .cache_block_bytes = sim->config.memory.block_bytes, .events = sim->events
    };
    for (size_t i = 0; i < SIM_INTEGER_REGISTERS; ++i) {
        sim->snapshot.integer[i] = (RegisterView){
            .reg = {REG_INT, (uint8_t)i},
            .value = {.kind = VALUE_INT, .as.integer_bits = i ? sim->initial.integer[i] : 0}
        };
    }
    for (size_t i = 0; i < SIM_FP_REGISTERS; ++i) {
        sim->snapshot.fp[i] = (RegisterView){
            .reg = {REG_FP, (uint8_t)i},
            .value = {.kind = VALUE_FP, .as.fp = sim->initial.fp[i]}
        };
    }
    refresh_snapshot(sim);
    return true;
}

bool sim_event(SimState *sim, CycleEvent event)
{
    if (sim->snapshot.event_count >= sim->event_capacity) {
        sim->failed = true;
        return false;
    }
    sim->events[sim->snapshot.event_count++] = event;
    return true;
}

SimStepResult sim_step(SimState *sim, SimError *error)
{
    if (sim->failed) {
        sim_error(error, 0, "Reset the simulator after a step error.");
        return SIM_STEP_ERROR;
    }
    if (sim->snapshot.halted) {
        return SIM_HALTED;
    }
    if (sim->snapshot.cycle == UINT64_MAX) {
        sim->failed = true;
        sim_error(error, 0, "Cycle counter exhausted.");
        return SIM_STEP_ERROR;
    }
    ++sim->snapshot.cycle;
    sim->snapshot.event_count = 0;
    SimStepResult result;
    if (sim->config.mode == MODE_TOMASULO) {
        result = tomasulo_advance(sim, error);
    } else {
        result = pipeline_advance(sim, error);
    }
    if (result == SIM_STEP_ERROR) {
        sim->failed = true;
        return result;
    }
    if (sim->failed) {
        sim_error(error, 0, "Cycle event capacity exceeded.");
        return SIM_STEP_ERROR;
    }
    refresh_snapshot(sim);
    return sim->snapshot.halted ? SIM_HALTED : SIM_ADVANCED;
}

const CycleSnapshot *sim_snapshot(const SimState *sim)
{
    return &sim->snapshot;
}

bool sim_read_memory(const SimState *sim, Address address, uint8_t *out, size_t count)
{
    return memory_read_bytes(sim->memory, address, out, count);
}

const char *starter_event_name(CycleEventKind kind)
{
    switch (kind) {
    case EVENT_ISSUE: return "Issue";
    case EVENT_ISSUE_STALL: return "Issue stalled";
    case EVENT_EXEC_START: return "Execution started";
    case EVENT_EXEC_COMPLETE: return "Execution complete";
    case EVENT_CDB_WRITE: return "CDB write";
    default: return "Cycle event";
    }
}
