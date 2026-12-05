#include "sim_internal.h"

/* Common baseline: only the first integer station is used by the starter.
 * P2 issue and execution owners will extend these phases to all stations. */
static void slot_event(SimState *sim, CycleEventKind kind, const SlotView *slot)
{
    sim_event(sim, (CycleEvent){.kind = kind, .id = slot->id, .pc = slot->pc});
}

/* Issue owner: extend allocation and operand/tag capture. */
static bool issue_instruction(SimState *sim, SimError *error)
{
    size_t i = sim->integer_start;
    SlotView *slot = &sim->slots[i];
    if (sim->next_issue_pc >= sim->program_count) return true;
    if (sim->occupied_at_start[i] || slot->status != SLOT_FREE) {
        sim_event(sim, (CycleEvent){.kind = EVENT_ISSUE_STALL,
            .pc = sim->next_issue_pc, .stall = STALL_NO_SLOT});
        return true;
    }
    Pc pc = sim->next_issue_pc;
    const Instruction *instruction = &sim->program[pc];
    if (instruction->opcode != OP_ADDI && instruction->opcode != OP_SUBI) {
        sim_error(error, instruction->source_line, "Starter scheduler supports ADDI and SUBI.");
        return false;
    }
    RegisterView *source = &sim->snapshot.integer[instruction->src[0].index];
    RegisterView *destination = &sim->snapshot.integer[instruction->dst.index];
    *slot = (SlotView){.unit = STATION_INT, .slot = 0, .status = SLOT_WAITING,
        .id = sim->next_id++, .pc = pc, .opcode = instruction->opcode,
        .operand = {{.value = source->value}},
        .execution_cycles_left = sim->config.latency[instruction->opcode]};
    sim->eligible_cycle[i] = sim->snapshot.cycle + 1;
    if (destination->reg.index != 0) destination->producer = slot->id;
    ++sim->next_issue_pc;
    slot_event(sim, EVENT_ISSUE, slot);
    return true;
}

/* Execution owner: extend to all slots, readiness and CDB wake-up. */
static void write_back(SimState *sim)
{
    size_t i = sim->integer_start;
    SlotView *slot = &sim->slots[i];
    if (slot->status != SLOT_WAITING_FOR_CDB) return;
    const Instruction *instruction = &sim->program[slot->pc];
    RegisterView *destination = &sim->snapshot.integer[instruction->dst.index];
    if (destination->producer == slot->id) {
        destination->value = sim->pending_results[i];
        destination->producer = NO_INSTRUCTION_ID;
    }
    slot_event(sim, EVENT_CDB_WRITE, slot);
    *slot = (SlotView){.unit = STATION_INT, .slot = 0, .status = SLOT_FREE, .pc = NO_PC};
    sim->pending_results[i] = (Value){0};
    sim->eligible_cycle[i] = 0;
}

static bool is_arithmetic_unit (UnitKind unit)
{
     if (unit == STATION_INT || unit == STATION_FP_ADD || unit == STATION_FP_MUL) {
         return true;
     }
     return false;
}

static bool operands_ready(const Instruction *instruction, const SlotView *slot)
{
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


