#include "sim_internal.h"

#include <stdlib.h>
#include <string.h>

/* Single-issue pipeline: fetch, decode, execute, memory, writeback.
 * Execution results forward to decode; writeback selects the oldest ready instruction. */
typedef enum { P_FETCH, P_WAITING, P_EXECUTING, P_MEM_READY, P_MEMORY, P_DONE } PipePhase;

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
    BranchPrediction prediction;
} PipeEntry;

struct PipelineState {
    PipeEntry *entries;             /* Program order, oldest first. */
    size_t count;
    size_t capacity;
    bool branch_pending;
    BranchCounter counter;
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

                if (e->phase == P_WAITING || e->phase == P_FETCH)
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

static struct PipelineState *state_create(SimState *sim)
{
    struct PipelineState *p = calloc(1, sizeof *p);
    size_t cap = 0;
    for (size_t u = 0; u < UNIT_COUNT; ++u) cap += sim->config.capacity[u];
    if (!cap) cap = 1;
    if (p) p->entries = calloc(cap, sizeof *p->entries);
    if (!p || !p->entries) { free(p); return NULL; }
    p->capacity = cap;
    p->counter = BR_STRONGLY_TAKEN;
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

/* ---- phase 1: memory completion and ready-instruction write-back ---- */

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
        e->eligible = sim->snapshot.cycle + 1;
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
    size_t index = 0;
    while (index < p->count) {
        if (p->entries[index].phase == P_DONE &&
            p->entries[index].eligible <= sim->snapshot.cycle)
            break;
        ++index;
    }
    if (index == p->count) return;
    PipeEntry e = p->entries[index];
    const Instruction *ins = &sim->program[e.pc];
    if (e.has_result) {
        RegisterView *dst = reg_view(sim, ins->dst);
        if (dst && !(ins->dst.bank == REG_INT && ins->dst.index == 0)) {
            if (dst->producer == e.id) {
                dst->value = e.result;
                dst->producer = NO_INSTRUCTION_ID;
            }
        }
        sim_event(sim, (CycleEvent){.kind = EVENT_CDB_WRITE, .id = e.id, .pc = e.pc,
            .detail.writeback = {.value = e.result}});
    }
    emit(sim, EVENT_PIPE_WB, e.id, e.pc, STALL_NONE);
    memmove(p->entries + index, p->entries + index + 1,
            (p->count - index - 1) * sizeof *p->entries);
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
    emit(sim, EVENT_PIPE_MEM, e->id, e->pc, STALL_NONE);
    return true;
}

static bool finish_execution(SimState *sim, PipeEntry *e, SimError *error)
{
    const Instruction *ins = &sim->program[e->pc];
    if (e->is_branch) {
        if (!isa_branch_taken(ins, e->operand[0], e->operand[1], &e->branch_taken, error)) return false;
        struct PipelineState *p = sim->pipeline;
        BranchResolution r = branch_resolve(p->counter, &e->prediction, e->branch_taken);
        p->counter = r.updated_counter;
        p->branch_pending = false;
        sim->snapshot.pending_branch = (BranchPrediction){0};
        sim_event(sim, (CycleEvent){.kind=EVENT_BRANCH_RESOLVE,.id=e->id,.pc=e->pc,.detail.resolution=r});
        if (r.mispredicted) {
            size_t index = (size_t)(e - p->entries);
            for (size_t j = index + 1; j < p->count; ++j)
                emit(sim, EVENT_FLUSH, p->entries[j].id, p->entries[j].pc, STALL_NONE);
            p->count = index + 1;
            sim->next_issue_pc = r.correct_next;
            p->resume_cycle = sim->snapshot.cycle + 1;
        }
    } else if (unit_of(ins->opcode) != BUFFER_LOAD && unit_of(ins->opcode) != BUFFER_STORE) {
        if (!isa_alu(ins, e->operand[0], e->operand[1], &e->result, error)) return false;
        e->has_result = true;
    }
    e->phase = P_MEM_READY;
    e->eligible = sim->snapshot.cycle + 1;
    emit(sim, EVENT_EXEC_COMPLETE, e->id, e->pc, STALL_NONE);
    return true;
}

static bool execute(SimState *sim, struct PipelineState *p, SimError *error)
{
    Cycle now = sim->snapshot.cycle;
    bool older_memory = false;
    /* Only loads and stores use the memory port; preserve memory order. */
    for (size_t i = 0; i < p->count; ++i) {
        PipeEntry *e = &p->entries[i];
        bool memory_op = e->unit == BUFFER_LOAD || e->unit == BUFFER_STORE;
        if (memory_op && e->phase != P_DONE) {
            if (older_memory || p->memory_busy) { older_memory = true; continue; }
            older_memory = true;
        }
        if (e->phase != P_MEM_READY || e->eligible > now) continue;
        if (e->unit == BUFFER_LOAD || e->unit == BUFFER_STORE) {
            if (!start_memory(sim,p,e,error)) return false;
        } else {
            emit(sim,EVENT_PIPE_MEM,e->id,e->pc,STALL_NONE);
            e->phase=P_DONE; e->eligible=now+1;
        }
    }
    for (size_t i=0;i<p->count;++i) {
        PipeEntry *e=&p->entries[i];
        if (e->phase==P_WAITING && e->eligible<=now) {
            e->phase=P_EXECUTING;
            e->left=sim->config.latency[sim->program[e->pc].opcode];
            emit(sim,EVENT_EXEC_START,e->id,e->pc,STALL_NONE);
        }
        if(e->phase==P_EXECUTING) {
            emit(sim,EVENT_PIPE_EX,e->id,e->pc,STALL_NONE);
            if (--e->left==0 && !finish_execution(sim,e,error)) return false;
        }
    }
    return true;
}

static bool sources_ready(SimState *sim, struct PipelineState *p, const Instruction *ins, Value out[2])
{
    for(int k=0;k<2;++k) {
        RegisterView *r=reg_view(sim,ins->src[k]);
        if(!r) {out[k]=(Value){0};continue;}
        out[k]=r->value;
        if(r->producer==NO_INSTRUCTION_ID) continue;
        bool found=false;
        for(size_t j=0;j<p->count;++j) {
            PipeEntry *e=&p->entries[j];
            if(e->id==r->producer && e->has_result) {out[k]=e->result;found=true;break;}
        }
        if(!found) return false;
    }
    return true;
}

static bool issue(SimState *sim, struct PipelineState *p, SimError *error)
{
    (void)error;
    Cycle now=sim->snapshot.cycle;
    for(size_t i=0;i<p->count;++i) {
        PipeEntry *e=&p->entries[i];
        if(e->phase!=P_FETCH) continue;
        const Instruction *ins=&sim->program[e->pc];
        RegisterView *dst=reg_view(sim,ins->dst);
        StallReason stall=STALL_NONE;
        if(p->branch_pending) stall=STALL_UNRESOLVED_BRANCH;
        else if(dst && !(ins->dst.bank==REG_INT && ins->dst.index==0) &&
                dst->producer!=NO_INSTRUCTION_ID) stall=STALL_OPERAND; /* WAW */
        else if(!sources_ready(sim,p,ins,e->operand)) stall=STALL_OPERAND;
        if(stall!=STALL_NONE) {emit(sim,EVENT_ISSUE_STALL,e->id,e->pc,stall);return true;}
        e->phase=P_WAITING;e->eligible=now+1;
        if(dst && !(ins->dst.bank==REG_INT && ins->dst.index==0)) dst->producer=e->id;
        emit(sim,EVENT_PIPE_ID,e->id,e->pc,STALL_NONE);
        if(e->is_branch) {
            e->prediction=branch_predict(p->counter,e->id,e->pc,ins->target,e->pc+1);
            p->branch_pending=true;sim->snapshot.pending_branch=e->prediction;
            sim->next_issue_pc=e->prediction.predicted_next;
            sim_event(sim,(CycleEvent){.kind=EVENT_BRANCH_PREDICT,.id=e->id,.pc=e->pc,.detail.prediction=e->prediction});
        }
        break;
    }
    if(now<p->resume_cycle || sim->next_issue_pc>=sim->program_count) return true;
    if(p->count==p->capacity) {emit(sim,EVENT_ISSUE_STALL,0,sim->next_issue_pc,STALL_NO_SLOT);return true;}
    Pc pc=sim->next_issue_pc++;
    PipeEntry *e=&p->entries[p->count++];
    *e=(PipeEntry){.unit=unit_of(sim->program[pc].opcode),.id=sim->next_id++,.pc=pc,.phase=P_FETCH,.is_branch=is_branch(sim->program[pc].opcode)};
    emit(sim,EVENT_ISSUE,e->id,pc,STALL_NONE);
    emit(sim,EVENT_PIPE_IF,e->id,pc,STALL_NONE);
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