#include "sim_internal.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static size_t count_event(const SimState *sim, CycleEventKind kind)
{
    size_t count = 0;
    for (size_t i = 0; i < sim->snapshot.event_count; i++) {
        if (sim->events[i].kind == kind)
            count++;
    }
    return count;
}

int main(void)
{
    Instruction program[5] = {
        {.dst = {REG_INT, 1}},
        {.dst = {REG_INT, 2}},
        {.dst = {REG_FP, 3}},
        {.opcode = OP_ADDI, .dst = {REG_INT, 4},
         .src = {{REG_INT, 2}, {REG_NONE, 0}}, .immediate = 2},
        {.dst = {REG_INT, 0}}
    };
    SlotView slots[6] = {
        {.unit = STATION_INT, .slot = 0, .status = SLOT_WAITING_FOR_CDB,
         .id = 7, .pc = 0},
        {.unit = STATION_INT, .slot = 1, .status = SLOT_WAITING_FOR_CDB,
         .id = 3, .pc = 1},
        {.unit = STATION_FP_ADD, .slot = 0, .status = SLOT_WAITING_FOR_CDB,
         .id = 9, .pc = 2},
        {.unit = STATION_INT, .slot = 2, .status = SLOT_WAITING,
         .id = 10, .pc = 3, .opcode = OP_ADDI,
         .operand = {{.producer = 3}, {.producer = 3}},
         .execution_cycles_left = 1},
        {.unit = STATION_INT, .slot = 3, .status = SLOT_HELD,
         .id = 11, .pc = 3, .operand = {{.producer = 3}}},
        {.unit = STATION_INT, .slot = 4, .status = SLOT_WAITING_FOR_CDB,
         .id = 12, .pc = 4}
    };
    Value results[6] = {
        {.kind = VALUE_INT, .as.integer_bits = 70},
        {.kind = VALUE_INT, .as.integer_bits = 5},
        {.kind = VALUE_FP, .as.fp = 2.5}, {0}, {0},
        {.kind = VALUE_INT, .as.integer_bits = 100}
    };
    Cycle eligible[6] = {0};
    bool occupied[6] = {0};
    CycleEvent events[64] = {0};
    SimError error = {0};
    MemoryConfig memory_config = {
        .backing_bytes = 16, .cache_bytes = 8, .block_bytes = 4,
        .hit_latency = 1, .miss_penalty = 2
    };
    Memory *memory = memory_create(&memory_config, NULL, 0, &error);
    CHECK(memory != NULL);
    SimState sim = {
        .program = program, .program_count = 5, .next_issue_pc = 5,
        .memory = memory,
        .slots = slots, .slot_count = 6,
        .pending_results = results, .eligible_cycle = eligible,
        .occupied_at_start = occupied, .events = events,
        .event_capacity = 64, .snapshot = {.cycle = 10}
    };
    sim.snapshot.integer[1].producer = 20; /* A younger writer owns R1. */
    sim.snapshot.integer[1].value = (Value){.kind = VALUE_INT, .as.integer_bits = 99};
    sim.snapshot.integer[2].producer = 3;
    sim.snapshot.integer[4].producer = 10;
    sim.snapshot.fp[3].producer = 9;

    /* ID 3 wins even though its station is not first in the array. */
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 1);
    CHECK(events[0].kind == EVENT_CDB_WRITE && events[0].id == 3);
    CHECK(slots[0].status == SLOT_WAITING_FOR_CDB);
    CHECK(slots[2].status == SLOT_WAITING_FOR_CDB);
    CHECK(slots[1].status == SLOT_FREE && slots[1].slot == 1);
    CHECK(results[1].kind == VALUE_NONE && eligible[1] == 0);
    CHECK(occupied[1]); /* Issue must not reuse this station this cycle. */
    CHECK(sim.snapshot.integer[2].value.as.integer_bits == 5);
    CHECK(sim.snapshot.integer[2].producer == NO_INSTRUCTION_ID);
    for (size_t j = 0; j < 2; j++) {
        CHECK(slots[3].operand[j].producer == NO_INSTRUCTION_ID);
        CHECK(slots[3].operand[j].value.as.integer_bits == 5);
    }
    CHECK(slots[3].status == SLOT_WAITING && eligible[3] == 11);
    CHECK(slots[4].status == SLOT_HELD && slots[4].operand[0].producer == 3);

    /* ID 7 broadcasts; it must not overwrite the younger writer's R1. */
    sim.snapshot.cycle++;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 1 && events[0].id == 7);
    CHECK(sim.snapshot.integer[1].producer == 20);
    CHECK(sim.snapshot.integer[1].value.as.integer_bits == 99);
    CHECK(slots[3].status == SLOT_WAITING_FOR_CDB);
    CHECK(results[3].as.integer_bits == 7);

    /* The FP result uses the FP register bank and keeps the station type. */
    sim.snapshot.cycle++;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 1 && events[0].id == 9);
    CHECK(sim.snapshot.fp[3].producer == NO_INSTRUCTION_ID);
    CHECK(sim.snapshot.fp[3].value.as.fp == 2.5);
    CHECK(slots[2].status == SLOT_FREE && slots[2].unit == STATION_FP_ADD);

    /* The awakened instruction broadcasts in a later cycle. */
    sim.snapshot.cycle++;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 1 && events[0].id == 10);
    CHECK(sim.snapshot.integer[4].value.as.integer_bits == 7);
    CHECK(sim.snapshot.integer[4].producer == NO_INSTRUCTION_ID);

    /* A result directed at R0 must leave R0 unchanged. */
    sim.snapshot.cycle++;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 1 && events[0].id == 12);
    CHECK(sim.snapshot.integer[0].value.as.integer_bits == 0);
    CHECK(sim.snapshot.integer[0].producer == NO_INSTRUCTION_ID);

    /* No completed instructions means no broadcast. */
    sim.snapshot.cycle++;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(count_event(&sim, EVENT_CDB_WRITE) == 0);
    memory_destroy(memory);
    puts("CDB arbitration and broadcast checks passed.");
    return 0;
}
