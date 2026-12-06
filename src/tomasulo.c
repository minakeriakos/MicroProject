#include "sim_internal.h"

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


static bool issue_instruction(SimState *sim, SimError *error)
{
    if (sim->next_issue_pc >= sim->program_count)
        return true;

    Pc pc = sim->next_issue_pc;
    const Instruction *instruction = &sim->program[pc];

    if (instruction->opcode != OP_ADDI &&
        instruction->opcode != OP_SUBI) {

        sim_error(error, instruction->source_line,
                  "Starter scheduler supports ADDI and SUBI.");
        return false;
    }

    /* Find an available integer reservation station. */
    UnitKind unit = get_unit_type(instruction->opcode);
    size_t i = find_free_slot(sim, unit);
    /* Stall if no suitable station is available. */
    if (i == sim->slot_count) {
        sim_event(sim, (CycleEvent){
            .kind = EVENT_ISSUE_STALL,
            .pc = sim->next_issue_pc,
            .stall = STALL_NO_SLOT
        });

        return true;
    }

    SlotView *slot = &sim->slots[i];

    RegisterView *source =
    get_register(sim, instruction->src[0]);

    RegisterView *destination =
    get_register(sim, instruction->dst);

    /* Fill the selected reservation station. */
    *slot = (SlotView){
        .unit = unit,
        .slot = slot->slot,
        .status = SLOT_WAITING,
        .id = sim->next_id++,
        .pc = pc,
        .opcode = instruction->opcode,
        .operand = {{
            .value = source->producer == NO_INSTRUCTION_ID
                     ? source->value : (Value){0},
            .producer = source->producer
        }},
        .execution_cycles_left =
            sim->config.latency[instruction->opcode]
    };

    /* Execution cannot begin in the issue cycle. */
    sim->eligible_cycle[i] = sim->snapshot.cycle + 1;

    /* Assign the destination register's producer tag. */
    if (destination != NULL) {
    if (destination->reg.bank != REG_INT ||
        destination->reg.index != 0) {

        destination->producer = slot->id;
    }
}

    ++sim->next_issue_pc;

    slot_event(sim, EVENT_ISSUE, slot);

    return true;
}

static size_t select_cdb_winner(const SimState *sim){
    /* This means no winner yet. */
    size_t winner = sim->slot_count;

    for (size_t i = 0; i < sim->slot_count; i++) {

        /* Skip instructions that have not finished. */
        if (sim->slots[i].status != SLOT_WAITING_FOR_CDB)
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
    slot_event(sim, EVENT_CDB_WRITE, &sim->slots[winner]);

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

static bool execute_instructions(SimState *sim, SimError *error)
{
    /* Check every station. */
    for (size_t i = 0; i < sim->slot_count; ++i) {
        SlotView *slot = &sim->slots[i];

        /* Skip branch stations and memory buffers. */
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

SimStepResult tomasulo_advance(SimState *sim, SimError *error)
{
    for (size_t i = 0; i < sim->slot_count; ++i)
        sim->occupied_at_start[i] = sim->slots[i].status != SLOT_FREE;
    write_back(sim);
    /* Branch resolution will be integrated here with P4. */
    if (!execute_instructions(sim, error) || !issue_instruction(sim, error))
        return SIM_STEP_ERROR;
    return SIM_ADVANCED;
}


