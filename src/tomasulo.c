#include "sim_internal.h"

#include <stdlib.h>

/* Common baseline: only the first integer station is used by the starter.
 * P2 issue and execution owners will extend these phases to all stations. */
static void slot_event(SimState *sim, CycleEventKind kind, const SlotView *slot)
{
    sim_event(sim, (CycleEvent){.kind = kind, .id = slot->id, .pc = slot->pc});
}


static UnitKind get_unit_type(Opcode opcode)
{
    if (opcode == OP_ADDI || opcode == OP_SUBI)
        return STATION_INT;

    if (opcode == OP_ADD_S || opcode == OP_SUB_S ||
        opcode == OP_ADD_D || opcode == OP_SUB_D)
        return STATION_FP_ADD;

    if (opcode == OP_MUL_S || opcode == OP_DIV_S ||
        opcode == OP_MUL_D || opcode == OP_DIV_D)
        return STATION_FP_MUL;

    if (opcode == OP_LW || opcode == OP_LD ||
        opcode == OP_L_S || opcode == OP_L_D)
        return BUFFER_LOAD;

    if (opcode == OP_SW || opcode == OP_SD ||
        opcode == OP_S_S || opcode == OP_S_D)
        return BUFFER_STORE;

    if (opcode == OP_BEQ || opcode == OP_BNE ||
        opcode == OP_BEQZ || opcode == OP_BNEZ)
        return STATION_BRANCH;

    return UNIT_COUNT;
}



static size_t find_free_slot(SimState *sim, UnitKind unit)
{
    for (size_t i = 0; i < sim->slot_count; ++i) {

        if (sim->slots[i].unit == unit &&
            sim->slots[i].status == SLOT_FREE &&
            !sim->occupied_at_start[i]) {

            return i;
        }
    }

    return sim->slot_count;
}


static RegisterView *get_register(SimState *sim, RegisterRef reg)
{
    if (reg.bank == REG_INT)
        return &sim->snapshot.integer[reg.index];

    if (reg.bank == REG_FP)
        return &sim->snapshot.fp[reg.index];

    return NULL;
}

static OperandView capture_operand(SimState *sim, RegisterRef reg)
{
    OperandView operand = {0};

    RegisterView *source = get_register(sim, reg);

    if (source == NULL)
        return operand;

    if (source->producer == NO_INSTRUCTION_ID) {
        operand.value = source->value;
    }
    else {
        operand.producer = source->producer;
    }

    return operand;
}


/* Fills a station and installs the destination tag. Used by normal issue and
 * by activation of held entries, so sources are always captured before the
 * entry's own destination tag is written. */
static void bind_slot(SimState *sim, size_t i, Pc pc, InstructionId id)
{
    const Instruction *instruction = &sim->program[pc];
    SlotView *slot = &sim->slots[i];
    RegisterView *destination = get_register(sim, instruction->dst);

    *slot = (SlotView){
        .unit = slot->unit,
        .slot = slot->slot,
        .status = SLOT_WAITING,
        .id = id,
        .pc = pc,
        .opcode = instruction->opcode,
        .operand = {
            capture_operand(sim, instruction->src[0]), /* Vj, Qj */
            capture_operand(sim, instruction->src[1])  /* Vk, Qk */
        },
        .execution_cycles_left = sim->config.latency[instruction->opcode]
    };

    /* Execution cannot begin in the issue or activation cycle. */
    sim->eligible_cycle[i] = sim->snapshot.cycle + 1;

    /* Assign the destination register's producer tag (R0 stays fixed). */
    if (destination != NULL &&
        (destination->reg.bank != REG_INT || destination->reg.index != 0)) {
        destination->producer = id;
    }
}

static void issue_stall(SimState *sim, Pc pc, StallReason reason)
{
    sim_event(sim, (CycleEvent){.kind = EVENT_ISSUE_STALL, .pc = pc, .stall = reason});
}

static bool issue_instruction(SimState *sim, SimError *error)
{
    if (sim->next_issue_pc >= sim->program_count)
        return true;

    Pc pc = sim->next_issue_pc;
    const Instruction *instruction = &sim->program[pc];
    UnitKind unit = get_unit_type(instruction->opcode);
    bool is_branch = unit == STATION_BRANCH;
    bool is_memory = unit == BUFFER_LOAD || unit == BUFFER_STORE;
    bool is_arithmetic = unit == STATION_INT ||
                         unit == STATION_FP_ADD ||
                         unit == STATION_FP_MUL;
    /* Behind an unresolved branch, instructions only reserve a held slot. */
    bool holding = branch_unit_busy(sim->branch);

    if (unit == UNIT_COUNT ||
        (!holding && !is_branch && !is_memory && !is_arithmetic)) {
        sim_error(error, instruction->source_line,
                  "Scheduler does not support this instruction yet.");
        return false;
    }

    /* Only one unresolved branch: a second branch waits at the queue head. */
    if (is_branch && holding) {
        issue_stall(sim, pc, STALL_UNRESOLVED_BRANCH);
        return true;
    }

    if (is_branch && (sim->config.latency[instruction->opcode] == 0 ||
                      instruction->target > sim->program_count)) {
        sim_error(error, instruction->source_line,
                  "Branch needs a positive latency and a valid target.");
        return false;
    }

    size_t i = find_free_slot(sim, unit);
    if (i == sim->slot_count) {
        issue_stall(sim, pc, STALL_NO_SLOT);
        return true;
    }

    if (holding) {
        InstructionId id = sim->next_id;
        if (!branch_unit_hold(sim->branch, id, pc)) {
            sim_error(error, instruction->source_line, "Could not reserve a held slot.");
            return false;
        }
        ++sim->next_id;
        SlotView *slot = &sim->slots[i];
        *slot = (SlotView){.unit = slot->unit, .slot = slot->slot, .status = SLOT_HELD,
                           .id = id, .pc = pc, .opcode = instruction->opcode};
        ++sim->next_issue_pc;
        slot_event(sim, EVENT_HELD, slot);
        return true;
    }

    InstructionId id = sim->next_id++;
    bind_slot(sim, i, pc, id);
    slot_event(sim, EVENT_ISSUE, &sim->slots[i]);

    if (is_branch) {
        BranchPrediction prediction;
        if (!branch_unit_issue(sim->branch, id, pc, instruction->target, pc + 1, &prediction)) {
            sim_error(error, instruction->source_line, "Branch unit rejected the branch.");
            return false;
        }
        sim->branch_slot = i;
        /* Fetch continues down the predicted path; its entries are held. */
        sim->next_issue_pc = prediction.predicted_next;
        sim_event(sim, (CycleEvent){.kind = EVENT_BRANCH_PREDICT, .id = id, .pc = pc,
                                    .detail.prediction = prediction});
    } else {
        ++sim->next_issue_pc;
    }
    return true;
}

static size_t select_cdb_winner(const SimState *sim){
    /* This means no winner yet. */
    size_t winner = sim->slot_count;

    for (size_t i = 0; i < sim->slot_count; i++) {

        /* Skip instructions that have not finished. */
        if (sim->slots[i].status != SLOT_WAITING_FOR_CDB)
            continue;

        /* A finished branch waits for resolution, not for the CDB. */
        if (sim->slots[i].unit == STATION_BRANCH)
            continue;

        /* Select the first completed instruction. */
        if (winner == sim->slot_count)
            winner = i;

        /* Select this instruction if it is older. */
        else if (sim->slots[i].id < sim->slots[winner].id)
            winner = i;
    }

    return winner;
}

static void broadcast_result(SimState *sim, size_t winner){
    InstructionId id = sim->slots[winner].id;
    Value result = sim->pending_results[winner];

    /* Check every waiting station. */
    for (size_t i = 0; i < sim->slot_count; i++) {
        if (sim->slots[i].status != SLOT_WAITING)
            continue;

        for (size_t j = 0; j < 2; j++) {

            /* Update operands waiting for this result. */
            if (sim->slots[i].operand[j].producer == id) {
                sim->slots[i].operand[j].value = result;
                sim->slots[i].operand[j].producer = NO_INSTRUCTION_ID;

                /* Allow execution next cycle. */
                sim->eligible_cycle[i] = sim->snapshot.cycle + 1;
            }
        }
    }

    /* Find the destination register. */
    Pc pc = sim->slots[winner].pc;
    RegisterRef reg = sim->program[pc].dst;
    RegisterView *destination = get_register(sim, reg);

    /* Update the register only if its producer still matches. */
    if (destination != NULL && destination->producer == id) {
        if (reg.bank != REG_INT || reg.index != 0) {
            destination->value = result;
            destination->producer = NO_INSTRUCTION_ID;
        }
    }

    /* Record the broadcast. */
    sim_event(sim, (CycleEvent){.kind = EVENT_CDB_WRITE, .id = id, .pc = pc,
        .detail.writeback = { .value = result, .unit = sim->slots[winner].unit,
            .slot = sim->slots[winner].slot, .station_known = true }});

    /* Keep the station's type and position when clearing it. */
    UnitKind unit = sim->slots[winner].unit;
    size_t position = sim->slots[winner].slot;

    sim->slots[winner] = (SlotView){
        .unit = unit,
        .slot = position,
        .status = SLOT_FREE,
        .pc = NO_PC
    };

    /* Clear the saved result and timing. */
    sim->pending_results[winner] = (Value){0};
    sim->eligible_cycle[winner] = 0;
}

/* Execution owner: extend to all slots, readiness and CDB wake-up. */
static void write_back(SimState *sim){
    /* Choose the oldest completed instruction. */
    size_t winner = select_cdb_winner(sim);

    /* Nothing is ready to broadcast. */
    if (winner == sim->slot_count)
        return;

    /* Broadcast one result this cycle. */
    broadcast_result(sim, winner);
}

static bool is_arithmetic_unit(UnitKind unit)
{
    /* Only these stations use arithmetic execution. */
    if (unit == STATION_INT || unit == STATION_FP_ADD || unit == STATION_FP_MUL) {
        return true;
    }
    return false;
}

static bool is_memory_unit(UnitKind unit)
{
    return unit == BUFFER_LOAD || unit == BUFFER_STORE;
}

static uint8_t memory_width(Opcode opcode)
{
    return opcode == OP_LD || opcode == OP_L_D ||
                   opcode == OP_SD || opcode == OP_S_D
               ? 8
               : 4;
}

static bool operands_ready(const Instruction *instruction, const SlotView *slot){
    if (instruction == NULL || slot == NULL)
        return false;

     for (size_t j = 0; j < 2; ++j) {
        /* This source is unused by the instruction. */
        if (instruction->src[j].bank == REG_NONE)
            continue;
        
         /* This source is still waiting or has no value. */
        if (slot->operand[j].producer != NO_INSTRUCTION_ID ||
            slot->operand[j].value.kind == VALUE_NONE)
            return false;
    }
    return true;
}

static MemoryOpView memory_view(const SlotView *slot)
{
    return (MemoryOpView){
        .id = slot->id,
        .kind = slot->unit == BUFFER_STORE ? MEM_STORE : MEM_LOAD,
        .address = slot->address,
        .width = memory_width(slot->opcode),
        .address_known = slot->address_known,
        .access_complete = slot->unit == BUFFER_LOAD &&
                           slot->status == SLOT_WAITING_FOR_CDB
    };
}

static bool memory_order_allows_slot(SimState *sim, size_t candidate_index,
                                     const MemoryOpView *candidate,
                                     bool *allowed, SimError *error)
{
    *allowed = false;
    MemoryOpView *active = calloc(sim->slot_count, sizeof *active);
    if (!active) {
        sim_error(error, 0, "Could not allocate active memory-operation views.");
        return false;
    }

    size_t active_count = 0;
    for (size_t i = 0; i < sim->slot_count; ++i) {
        const SlotView *slot = &sim->slots[i];
        if (i == candidate_index || !is_memory_unit(slot->unit) ||
            slot->status == SLOT_FREE || slot->status == SLOT_HELD) {
            continue;
        }
        active[active_count++] = memory_view(slot);
    }

    *allowed = memory_order_allows(candidate, active, active_count);
    free(active);
    return true;
}

static bool execute_memory(SimState *sim, size_t i, SimError *error)
{
    SlotView *slot = &sim->slots[i];
    if (slot->status != SLOT_WAITING ||
        sim->eligible_cycle[i] > sim->snapshot.cycle) {
        return true;
    }

    const Instruction *instruction = &sim->program[slot->pc];
    if (!operands_ready(instruction, slot)) {
        return true;
    }

    if (!slot->address_known) {
        if (slot->operand[0].value.kind != VALUE_INT ||
            !memory_effective_address(slot->operand[0].value.as.integer_bits,
                                      instruction->immediate,
                                      memory_width(instruction->opcode),
                                      sim->config.memory.backing_bytes,
                                      &slot->address, error)) {
            if (error && !error->message[0]) {
                sim_error(error, instruction->source_line,
                          "Memory base register is not an integer value.");
            } else if (error) {
                error->source_line = instruction->source_line;
            }
            return false;
        }
        slot->address_known = true;
    }

    MemoryOpView operation = memory_view(slot);
    bool allowed;
    if (!memory_order_allows_slot(sim, i, &operation, &allowed, error))
        return false;
    if (!allowed) {
        sim_event(sim, (CycleEvent){
            .kind = EVENT_MEMORY_WAIT, .id = slot->id, .pc = slot->pc,
            .stall = STALL_MEMORY_ORDER
        });
        return true;
    }

    MemoryRequest request = {
        .op = operation,
        .opcode = slot->opcode,
        .store_value = slot->operand[1].value,
        .instruction_latency = sim->config.latency[slot->opcode]
    };
    MemoryStart started = memory_begin(sim->memory, &request,
                                       sim->snapshot.cycle, error);
    if (started == MEM_START_ERROR) {
        if (error && !error->source_line) {
            error->source_line = instruction->source_line;
        }
        return false;
    }
    if (started == MEM_PORT_BUSY) {
        sim_event(sim, (CycleEvent){
            .kind = EVENT_MEMORY_WAIT, .id = slot->id, .pc = slot->pc,
            .stall = STALL_MEMORY_PORT
        });
        return true;
    }

    slot->status = SLOT_EXECUTING;
    slot_event(sim, EVENT_EXEC_START, slot);
    return true;
}

static bool execute_branch(SimState *sim, size_t i, SimError *error);

static bool execute_instructions(SimState *sim, SimError *error)
{
    /* Check every station. */
    for (size_t i = 0; i < sim->slot_count; ++i) {
        SlotView *slot = &sim->slots[i];

        if (slot->unit == STATION_BRANCH) {
            if (!execute_branch(sim, i, error))
                return false;
            continue;
        }

        if (is_memory_unit(slot->unit)) {
            if (!execute_memory(sim, i, error))
                return false;
            continue;
        }

        if (!is_arithmetic_unit(slot->unit))
            continue;

        /* Check whether this waiting instruction can start now. */
        if (slot->status == SLOT_WAITING &&
            sim->eligible_cycle[i] <= sim->snapshot.cycle) {

            const Instruction *instruction = &sim->program[slot->pc];

            /* Start only when all required input values are ready. */
            if (operands_ready(instruction, slot)) {
                slot->status = SLOT_EXECUTING;
                slot_event(sim, EVENT_EXEC_START, slot);
            }
        }

        /* Skip this station if it is not executing. */
        if (slot->status != SLOT_EXECUTING)
            continue;

        const Instruction *instruction = &sim->program[slot->pc];

        /* Count one execution cycle, including the start cycle. */
        if (--slot->execution_cycles_left == 0) {

            /* Calculate the result and save it for write-back. */
            if (!isa_alu(instruction,
                         slot->operand[0].value,
                         slot->operand[1].value,
                         &sim->pending_results[i],
                         error))
                return false;

            /* Execution is finished; wait for a CDB broadcast. */
            slot->status = SLOT_WAITING_FOR_CDB;
            slot_event(sim, EVENT_EXEC_COMPLETE, slot);
        }
    }

    return true;
}

static void free_slot(SimState *sim, size_t i)
{
    sim->slots[i] = (SlotView){.unit = sim->slots[i].unit, .slot = sim->slots[i].slot,
                               .status = SLOT_FREE, .pc = NO_PC};
    sim->pending_results[i] = (Value){0};
    sim->eligible_cycle[i] = 0;
}

static bool poll_memory(SimState *sim, SimError *error)
{
    MemoryCompletion completion;
    MemoryPoll result = memory_poll(sim->memory, sim->snapshot.cycle,
                                    &completion, error);
    if (result == MEM_COMPLETION_ERROR)
        return false;
    if (result != MEM_COMPLETED)
        return true;

    size_t i = sim->slot_count;
    for (size_t candidate = 0; candidate < sim->slot_count; ++candidate) {
        if (sim->slots[candidate].id == completion.id &&
            sim->slots[candidate].status == SLOT_EXECUTING &&
            is_memory_unit(sim->slots[candidate].unit)) {
            i = candidate;
            break;
        }
    }
    if (i == sim->slot_count) {
        sim_error(error, 0, "Memory completion has no active station.");
        return false;
    }

    SlotView *slot = &sim->slots[i];
    CycleEvent cache_event = {
        .kind = EVENT_CACHE_ACCESS, .id = slot->id, .pc = slot->pc,
        .detail.cache = {
            .hits = completion.blocks_hit,
            .misses = completion.blocks_missed
        }
    };
    if (!sim_event(sim, cache_event))
        return false;
    slot_event(sim, EVENT_EXEC_COMPLETE, slot);

    if (completion.kind == MEM_LOAD) {
        sim->pending_results[i] = completion.load_value;
        slot->status = SLOT_WAITING_FOR_CDB;
    } else {
        if (!sim_event(sim, (CycleEvent){
            .kind = EVENT_STORE_COMMIT, .id = slot->id, .pc = slot->pc
        }))
            return false;
        free_slot(sim, i);
    }
    return true;
}

static size_t find_slot_by_id(const SimState *sim, InstructionId id, SlotStatus status)
{
    for (size_t i = 0; i < sim->slot_count; ++i) {
        if (sim->slots[i].id == id && sim->slots[i].status == status)
            return i;
    }
    return sim->slot_count;
}

/* Phase 3 for a branch station: when it finishes, record the actual direction.
 * Resolution happens at the start of the next cycle. */
static bool execute_branch(SimState *sim, size_t i, SimError *error)
{
    SlotView *slot = &sim->slots[i];
    const Instruction *instruction = &sim->program[slot->pc];

    if (slot->status == SLOT_WAITING && sim->eligible_cycle[i] <= sim->snapshot.cycle &&
        operands_ready(instruction, slot)) {
        slot->status = SLOT_EXECUTING;
        slot_event(sim, EVENT_EXEC_START, slot);
    }
    if (slot->status != SLOT_EXECUTING || --slot->execution_cycles_left != 0)
        return true;

    bool taken;
    if (!isa_branch_taken(instruction, slot->operand[0].value, slot->operand[1].value,
                          &taken, error))
        return false;
    sim->branch_taken = taken;
    sim->branch_ready = true;
    slot->status = SLOT_WAITING_FOR_CDB;
    slot_event(sim, EVENT_EXEC_COMPLETE, slot);
    return true;
}

/* Phase 2: apply last cycle's branch outcome. A correct path activates held
 * entries in ID order; a redirect flushes them and moves fetch to the corrected
 * PC. Sets *redirected so issue resumes only the following cycle. */
static bool resolve_branch(SimState *sim, bool *redirected, SimError *error)
{
    *redirected = false;
    if (!sim->branch_ready)
        return true;
    sim->branch_ready = false;

    BranchResolution resolution;
    size_t count = 0;
    bool flushed = false;
    Pc branch_pc = sim->slots[sim->branch_slot].pc;
    if (!branch_unit_recover(sim->branch, sim->branch_taken, &resolution,
                             sim->held_scratch, sim->slot_count, &count, &flushed)) {
        sim_error(error, 0, "Branch finished with no pending branch.");
        return false;
    }

    sim_event(sim, (CycleEvent){.kind = EVENT_BRANCH_RESOLVE, .id = resolution.branch_id,
                                .pc = branch_pc, .detail.resolution = resolution});
    slot_event(sim, EVENT_RELEASE, &sim->slots[sim->branch_slot]);
    free_slot(sim, sim->branch_slot);

    for (size_t k = 0; k < count; ++k) {
        HeldEntry entry = sim->held_scratch[k];
        size_t i = find_slot_by_id(sim, entry.id, SLOT_HELD);
        if (i == sim->slot_count) {
            sim_error(error, 0, "Held entry has no station.");
            return false;
        }
        if (flushed) {
            slot_event(sim, EVENT_FLUSH, &sim->slots[i]);
            free_slot(sim, i);
        } else {
            bind_slot(sim, i, entry.pc, entry.id);
            slot_event(sim, EVENT_ISSUE, &sim->slots[i]);
        }
    }

    if (flushed) {
        sim->next_issue_pc = resolution.correct_next;
        *redirected = true;
    }
    return true;
}

SimStepResult tomasulo_advance(SimState *sim, SimError *error)
{
    for (size_t i = 0; i < sim->slot_count; ++i)
        sim->occupied_at_start[i] = sim->slots[i].status != SLOT_FREE;
    if (!poll_memory(sim, error))
        return SIM_STEP_ERROR;
    write_back(sim);
    bool redirected;
    if (!resolve_branch(sim, &redirected, error) || !execute_instructions(sim, error))
        return SIM_STEP_ERROR;
    /* After a redirect, issue resumes the following cycle. */
    if (!redirected && !issue_instruction(sim, error))
        return SIM_STEP_ERROR;
    const BranchPrediction *pending = branch_unit_pending(sim->branch);
    sim->snapshot.pending_branch = pending ? *pending : (BranchPrediction){0};
    return SIM_ADVANCED;
}


