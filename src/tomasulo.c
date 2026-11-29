#include "sim_internal.h"

/* P2: grow this single-slot path into separate, configurable station banks. */
static bool issue_integer(SimState *sim, SimError *error)
{
    Pc pc = sim->next_issue_pc;
    const Instruction *instruction = &sim->program[pc];
    if (instruction->opcode != OP_ADDI && instruction->opcode != OP_SUBI) {
        sim_error(error, instruction->source_line, "Starter scheduler supports ADDI and SUBI.");
        return false;
    }
    RegisterView *source = &sim->snapshot.integer[instruction->src[0].index];
    RegisterView *destination = &sim->snapshot.integer[instruction->dst.index];
    sim->slot = (SlotView){
        .unit = STATION_INT, .status = SLOT_WAITING, .id = sim->next_id++,
        .pc = pc, .opcode = instruction->opcode,
        .operand = {{.value = source->value}}, .execution_cycles_left = sim->config.latency[instruction->opcode]
    };
    if (destination->reg.index != 0) {
        destination->producer = sim->slot.id;
    }
    ++sim->next_issue_pc;
    sim_event(sim, EVENT_ISSUE);
    return true;
}

static void broadcast(SimState *sim, const Instruction *instruction)
{
    RegisterView *destination = &sim->snapshot.integer[instruction->dst.index];
    if (destination->producer == sim->slot.id) {
        destination->value = sim->pending_result;
        destination->producer = NO_INSTRUCTION_ID;
    }
    sim_event(sim, EVENT_CDB_WRITE);
    sim->slot = (SlotView){.unit = STATION_INT, .status = SLOT_FREE, .pc = NO_PC};
}

SimStepResult tomasulo_advance(SimState *sim, SimError *error)
{
    SlotView *slot = &sim->slot;
    if (slot->status == SLOT_FREE) {
        if (sim->next_issue_pc < sim->program_count && !issue_integer(sim, error)) {
            return SIM_STEP_ERROR;
        }
        return SIM_ADVANCED;
    }

    if (sim->next_issue_pc < sim->program_count) {
        sim->events[sim->snapshot.event_count++] = (CycleEvent){
            .kind = EVENT_ISSUE_STALL, .pc = sim->next_issue_pc, .stall = STALL_NO_SLOT
        };
    }
    const Instruction *instruction = &sim->program[slot->pc];
    if (slot->status == SLOT_WAITING_FOR_CDB) {
        broadcast(sim, instruction);
        return SIM_ADVANCED;
    }
    if (slot->status == SLOT_WAITING) {
        slot->status = SLOT_EXECUTING;
        sim_event(sim, EVENT_EXEC_START);
    }
    if (--slot->execution_cycles_left == 0) {
        if (!isa_alu(instruction, slot->operand[0].value, (Value){0}, &sim->pending_result, error)) {
            return SIM_STEP_ERROR;
        }
        slot->status = SLOT_WAITING_FOR_CDB;
        sim_event(sim, EVENT_EXEC_COMPLETE);
    }
    return SIM_ADVANCED;
}
