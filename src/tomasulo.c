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

static bool execute_instructions(SimState *sim, SimError *error)
{
    size_t i = sim->integer_start;
    SlotView *slot = &sim->slots[i];
    if (slot->status == SLOT_WAITING && sim->eligible_cycle[i] <= sim->snapshot.cycle) {
        slot->status = SLOT_EXECUTING;
        slot_event(sim, EVENT_EXEC_START, slot);
    }
    if (slot->status != SLOT_EXECUTING) return true;
    const Instruction *instruction = &sim->program[slot->pc];
    if (--slot->execution_cycles_left == 0) {
        if (!isa_alu(instruction, slot->operand[0].value, (Value){0},
                     &sim->pending_results[i], error)) return false;
        slot->status = SLOT_WAITING_FOR_CDB;
        slot_event(sim, EVENT_EXEC_COMPLETE, slot);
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
