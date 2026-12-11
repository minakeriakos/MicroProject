#include "sim_internal.h"

#include <stdlib.h>
#include <string.h>

/*
 * P5: regular (in-order) pipeline.
 *
 * Policy (confirm exact counts with the TA before freezing tests):
 *  - Issue: one instruction per cycle, strictly in program order. The head
 *    stalls (and blocks everything younger) when
 *      * a source register still has a producer (RAW)           -> STALL_OPERAND
 *      * the unit class is full                                 -> STALL_NO_SLOT
 *      * a branch is unresolved (no prediction in this mode)    -> STALL_UNRESOLVED_BRANCH
 *    Issue sees write-backs of the same cycle. Operands are read at issue.
 *  - Execute: starts in program order only (an entry never starts before all
 *    older entries have started). Issued in C -> earliest start C+1.
 *    Latency N started at C executes C..C+N-1 and is ready for write-back at C+N.
 *  - Memory: one transaction at a time, in order, so address clashes cannot
 *    reorder anything. A busy port stalls the entry (STALL_MEMORY_PORT).
 *  - Write-back: one entry per cycle, oldest first (in-order). Stores and
 *    branches retire in order without a register write.
 *  - Branch: resolved when execution finishes; issue resumes the next cycle at
 *    the correct PC. Nothing wrong-path is ever issued, so no flush is needed.
 *
 * Phase order per cycle mirrors the Tomasulo contract:
 *   1 poll memory + write back, 2 execute, 3 issue.
 */

typedef enum { P_WAITING, P_EXECUTING, P_MEMORY, P_DONE } PipePhase;

typedef struct {
    UnitKind unit;
    InstructionId id;
    Pc pc;
    PipePhase phase;
    Cycle eligible;                 /* First cycle execution may start. */
    Cycle left;                     /* Execute cycles remaining. */
    Value operand[2];               /* Captured at issue. */
    Value result;
    bool has_result;
    bool is_branch;
    bool branch_taken;
} PipeEntry;

struct PipelineState {
    PipeEntry *entries;             /* Program order, oldest first. */
    size_t count;
    size_t capacity;
    bool branch_pending;
    Cycle resume_cycle;             /* Issue allowed from this cycle after a branch. */
    bool memory_busy;
};

/* ---- adapters: the only places that touch SimState layout ---- */

static void emit(SimState *sim, CycleEventKind kind,
                 InstructionId id, Pc pc, StallReason stall)
{
    sim_event(sim, (CycleEvent){
        .kind = kind,
        .id = id,
        .pc = pc,
        .stall = stall
    });
}

/* Publish the oldest in-flight entry so the snapshot/halt logic sees work. */
static void publish(SimState *sim, const struct PipelineState *p)
{
    /* Clear all snapshot slots while preserving their type and position. */
    for (size_t i = 0; i < sim->slot_count; ++i) {

        UnitKind unit = sim->slots[i].unit;
        size_t position = sim->slots[i].slot;

        sim->slots[i] = (SlotView){
            .unit = unit,
            .slot = position,
            .status = SLOT_FREE,
            .pc = NO_PC
        };
    }

    /* Publish all active pipeline entries. */
    for (size_t i = 0; i < p->count; ++i) {

        const PipeEntry *e = &p->entries[i];

        for (size_t j = 0; j < sim->slot_count; ++j) {

            if (sim->slots[j].unit == e->unit &&
                sim->slots[j].status == SLOT_FREE) {

                sim->slots[j].id = e->id;
                sim->slots[j].pc = e->pc;
                sim->slots[j].opcode = sim->program[e->pc].opcode;
                sim->slots[j].execution_cycles_left = e->left;

                sim->slots[j].operand[0].value = e->operand[0];
                sim->slots[j].operand[1].value = e->operand[1];

                if (e->phase == P_WAITING)
                    sim->slots[j].status = SLOT_WAITING;

                else if (e->phase == P_DONE)
                    sim->slots[j].status = SLOT_WAITING_FOR_CDB;

                else
                    sim->slots[j].status = SLOT_EXECUTING;

                break;
            }
        }
    }
}
/* ---- helpers ---- */

static UnitKind unit_of(Opcode op)
{
    switch (op) {
    case OP_ADDI: case OP_SUBI: return STATION_INT;
    case OP_ADD_S: case OP_SUB_S: case OP_ADD_D: case OP_SUB_D: return STATION_FP_ADD;
    case OP_MUL_S: case OP_DIV_S: case OP_MUL_D: case OP_DIV_D: return STATION_FP_MUL;
    case OP_LW: case OP_LD: case OP_L_S: case OP_L_D: return BUFFER_LOAD;
    case OP_SW: case OP_SD: case OP_S_S: case OP_S_D: return BUFFER_STORE;
    default: return STATION_BRANCH;
    }
}

static bool is_load(Opcode op) { return unit_of(op) == BUFFER_LOAD; }
static bool is_store(Opcode op) { return unit_of(op) == BUFFER_STORE; }
static bool is_branch(Opcode op) { return unit_of(op) == STATION_BRANCH; }

static uint8_t mem_width(Opcode op)
{
    return (op == OP_LD || op == OP_L_D || op == OP_SD || op == OP_S_D) ? 8 : 4;
}

static RegisterView *reg_view(SimState *sim, RegisterRef ref)
{
    if (ref.bank == REG_INT) return &sim->snapshot.integer[ref.index];
    if (ref.bank == REG_FP) return &sim->snapshot.fp[ref.index];
    return NULL;
}

static size_t count_unit(const struct PipelineState *p, UnitKind unit)
{
    size_t n = 0;
    for (size_t i = 0; i < p->count; ++i) n += p->entries[i].unit == unit;
    return n;
}

static struct PipelineState *state_create(SimState *sim)
{
    struct PipelineState *p = calloc(1, sizeof *p);
    size_t cap = 0;
    for (size_t u = 0; u < UNIT_COUNT; ++u) cap += sim->config.capacity[u];
    if (!cap) cap = 1;
    if (p) p->entries = calloc(cap, sizeof *p->entries);
    if (!p || !p->entries) { free(p); return NULL; }
    p->capacity = cap;
    return p;
}

void pipeline_destroy(SimState *sim)
{
    if (sim->pipeline) {
        free(sim->pipeline->entries);
        free(sim->pipeline);
        sim->pipeline = NULL;
    }
}

/* ---- phase 1: memory completion and in-order write-back ---- */

static bool poll_memory(SimState *sim, struct PipelineState *p, SimError *error)
{
    if (!p->memory_busy) return true;
    MemoryCompletion done;
    MemoryPoll poll = memory_poll(sim->memory, sim->snapshot.cycle, &done, error);
    if (poll == MEM_COMPLETION_ERROR) return false;
    if (poll != MEM_COMPLETED) return true;
    for (size_t i = 0; i < p->count; ++i) {
        PipeEntry *e = &p->entries[i];
        if (e->id != done.id) continue;
        e->phase = P_DONE;
        if (done.kind == MEM_LOAD) { e->result = done.load_value; e->has_result = true; }
        emit(sim, EVENT_CACHE_ACCESS, e->id, e->pc, STALL_NONE);
        if (sim->events[sim->snapshot.event_count - 1].id == e->id) {
            sim->events[sim->snapshot.event_count - 1].detail.cache.hits = done.blocks_hit;
            sim->events[sim->snapshot.event_count - 1].detail.cache.misses = done.blocks_missed;
        }
        if (done.kind == MEM_STORE) emit(sim, EVENT_STORE_COMMIT, e->id, e->pc, STALL_NONE);
    }
    p->memory_busy = false;
    return true;
}

static void write_back(SimState *sim, struct PipelineState *p)
{
    if (p->count == 0 || p->entries[0].phase != P_DONE) return;
    PipeEntry e = p->entries[0];
    const Instruction *ins = &sim->program[e.pc];
    if (e.has_result) {
        RegisterView *dst = reg_view(sim, ins->dst);
        if (dst && !(ins->dst.bank == REG_INT && ins->dst.index == 0)) {
            dst->value = e.result;
            if (dst->producer == e.id) dst->producer = NO_INSTRUCTION_ID;
        }
        sim_event(sim, (CycleEvent){.kind = EVENT_CDB_WRITE, .id = e.id, .pc = e.pc,
            .detail.writeback = {.value = e.result}});
    }
    memmove(p->entries, p->entries + 1, (p->count - 1) * sizeof *p->entries);
    --p->count;
}

/* ---- phase 2: execute (in-order start) ---- */

static bool start_memory(SimState *sim, struct PipelineState *p, PipeEntry *e, SimError *error)
{
    const Instruction *ins = &sim->program[e->pc];
    uint8_t width = mem_width(ins->opcode);
    Address address;
    if (e->operand[0].kind != VALUE_INT ||
        !memory_effective_address(e->operand[0].as.integer_bits, ins->immediate, width,
                                  sim->config.memory.backing_bytes, &address, error)) {
        if (error && !error->message[0]) sim_error(error, ins->source_line, "Bad memory base register.");
        if (error) error->source_line = ins->source_line;
        return false;
    }
    MemoryRequest request = {
        .op = {.id = e->id, .kind = is_store(ins->opcode) ? MEM_STORE : MEM_LOAD,
               .address = address, .width = width, .address_known = true},
        .opcode = ins->opcode, .store_value = e->operand[1],
        .instruction_latency = sim->config.latency[ins->opcode]
    };
    MemoryStart started = memory_begin(sim->memory, &request, sim->snapshot.cycle, error);
    if (started == MEM_START_ERROR) return false;
    if (started == MEM_PORT_BUSY) {
        emit(sim, EVENT_MEMORY_WAIT, e->id, e->pc, STALL_MEMORY_PORT);
        return true;
    }
    p->memory_busy = true;
    e->phase = P_MEMORY;
    emit(sim, EVENT_EXEC_START, e->id, e->pc, STALL_NONE);
    return true;
}

static bool finish_execution(SimState *sim, PipeEntry *e, SimError *error)
{
    const Instruction *ins = &sim->program[e->pc];
    if (e->is_branch) {
        if (!isa_branch_taken(ins, e->operand[0], e->operand[1], &e->branch_taken, error)) return false;
        struct PipelineState *p = sim->pipeline;
        sim->next_issue_pc = e->branch_taken ? ins->target : e->pc + 1;
        p->branch_pending = false;
        p->resume_cycle = sim->snapshot.cycle + 1;
        emit(sim, EVENT_BRANCH_RESOLVE, e->id, e->pc, STALL_NONE);
        sim->events[sim->snapshot.event_count - 1].detail.resolution = (BranchResolution){
            .branch_id = e->id, .correct_next = sim->next_issue_pc,
            .actual_taken = e->branch_taken};
    } else if (unit_of(ins->opcode) != BUFFER_LOAD && unit_of(ins->opcode) != BUFFER_STORE) {
        if (!isa_alu(ins, e->operand[0], e->operand[1], &e->result, error)) return false;
        e->has_result = true;
    }
    e->phase = P_DONE;
    emit(sim, EVENT_EXEC_COMPLETE, e->id, e->pc, STALL_NONE);
    return true;
}

static bool execute(SimState *sim, struct PipelineState *p, SimError *error)
{
    Cycle now = sim->snapshot.cycle;
    bool older_started = true;
    for (size_t i = 0; i < p->count; ++i) {
        PipeEntry *e = &p->entries[i];
        if (e->phase == P_EXECUTING) {
            if (--e->left == 0 && !finish_execution(sim, e, error)) return false;
        } else if (e->phase == P_WAITING) {
            if (!older_started || e->eligible > now) {
                older_started = false;      /* no younger bypass */
                continue;
            }
            const Instruction *ins = &sim->program[e->pc];
            if (is_load(ins->opcode) || is_store(ins->opcode)) {
                if (!start_memory(sim, p, e, error)) return false;
                if (e->phase == P_WAITING) older_started = false;
            } else {
                e->phase = P_EXECUTING;
                e->left = sim->config.latency[ins->opcode];
                emit(sim, EVENT_EXEC_START, e->id, e->pc, STALL_NONE);
                if (--e->left == 0 && !finish_execution(sim, e, error)) return false;
            }
        }
        /* An entry still waiting for memory or not yet started blocks younger starts. */
    }
    return true;
}

/* ---- phase 3: issue ---- */

static bool sources_ready(SimState *sim, const Instruction *ins, Value out[2])
{
    for (int i = 0; i < 2; ++i) {
        RegisterView *r = reg_view(sim, ins->src[i]);
        if (!r) { out[i] = (Value){0}; continue; }
        if (r->producer != NO_INSTRUCTION_ID) return false;
        out[i] = r->value;
    }
    return true;
}

static bool issue(SimState *sim, struct PipelineState *p, SimError *error)
{
    if (sim->next_issue_pc >= sim->program_count) return true;
    Pc pc = sim->next_issue_pc;
    const Instruction *ins = &sim->program[pc];
    Cycle now = sim->snapshot.cycle;
    StallReason stall = STALL_NONE;
    Value operand[2];

    if (p->branch_pending || now < p->resume_cycle) stall = STALL_UNRESOLVED_BRANCH;
    else if (p->count >= p->capacity ||
             count_unit(p, unit_of(ins->opcode)) >= sim->config.capacity[unit_of(ins->opcode)])
        stall = STALL_NO_SLOT;
    else if (!sources_ready(sim, ins, operand)) stall = STALL_OPERAND;

    if (stall != STALL_NONE) {
        emit(sim, EVENT_ISSUE_STALL, NO_INSTRUCTION_ID, pc, stall);
        return true;
    }
    (void)error;
    PipeEntry *e = &p->entries[p->count++];
    *e = (PipeEntry){.unit = unit_of(ins->opcode), .id = sim->next_id++, .pc = pc,
        .phase = P_WAITING, .eligible = now + 1, .operand = {operand[0], operand[1]},
        .is_branch = is_branch(ins->opcode)};
    RegisterView *dst = reg_view(sim, ins->dst);
    if (dst && !(ins->dst.bank == REG_INT && ins->dst.index == 0)) dst->producer = e->id;
    if (e->is_branch) p->branch_pending = true;
    ++sim->next_issue_pc;
    emit(sim, EVENT_ISSUE, e->id, pc, STALL_NONE);
    return true;
}

SimStepResult pipeline_advance(SimState *sim, SimError *error)
{
    if (sim->snapshot.cycle == 1) {          /* first step after create/reset */
        pipeline_destroy(sim);
    }
    if (!sim->pipeline) {
        sim->pipeline = state_create(sim);
        if (!sim->pipeline) {
            sim_error(error, 0, "Could not allocate the regular pipeline.");
            return SIM_STEP_ERROR;
        }
    }
    struct PipelineState *p = sim->pipeline;
    if (!poll_memory(sim, p, error)) return SIM_STEP_ERROR;
    write_back(sim, p);
    if (!execute(sim, p, error)) return SIM_STEP_ERROR;
    if (!issue(sim, p, error)) return SIM_STEP_ERROR;
    publish(sim, p);
    return SIM_ADVANCED;
}