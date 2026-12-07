#include "sim_internal.h"
#include "starter.h"
#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static size_t event_count(const SimState *sim, CycleEventKind kind,
                          InstructionId id)
{
    size_t count = 0;
    for (size_t i = 0; i < sim->snapshot.event_count; ++i)
        if (sim->events[i].kind == kind && sim->events[i].id == id)
            ++count;
    return count;
}

static int test_floating_point(void)
{
    SimError error = {0};

    /* Create the assembly program. */
    FILE *file = fopen("fp_test.asm", "w");
    CHECK(file != NULL);

    fputs("ADD.D F2, F0, F1\n"
          "SUB.D F4, F2, F1\n"
          "MUL.D F6, F2, F4\n"
          "DIV.D F8, F6, F1\n", file);

    fclose(file);

    Program *program = program_load_file("fp_test.asm", &error);
    remove("fp_test.asm");
    CHECK(program != NULL);

    SimConfig config = starter_config();

    /* Initialize floating-point registers. */
    SimInitialState initial = {0};
    initial.fp[0] = 10.0;
    initial.fp[1] = 2.0;

    SimState *sim = sim_create(&config, program, &initial, &error);
    program_destroy(program);
    CHECK(sim != NULL);

    /* Run the simulator. */
    int cycles = 0;

    while (!sim_snapshot(sim)->halted && cycles < 100) {
        CHECK(sim_step(sim, &error) != SIM_STEP_ERROR);
        cycles++;
    }

    CHECK(sim_snapshot(sim)->halted);

    const CycleSnapshot *snapshot = sim_snapshot(sim);

    /* Check arithmetic results. */
    CHECK(snapshot->fp[2].value.as.fp == 12.0);
    CHECK(snapshot->fp[4].value.as.fp == 10.0);
    CHECK(snapshot->fp[6].value.as.fp == 120.0);
    CHECK(snapshot->fp[8].value.as.fp == 60.0);

    /* Check that destination tags are cleared. */
    CHECK(snapshot->fp[2].producer == NO_INSTRUCTION_ID);
    CHECK(snapshot->fp[4].producer == NO_INSTRUCTION_ID);
    CHECK(snapshot->fp[6].producer == NO_INSTRUCTION_ID);
    CHECK(snapshot->fp[8].producer == NO_INSTRUCTION_ID);

    sim_destroy(sim);

    puts("Floating-point numerical correctness checks passed.");

    return 0;
}

int main(void)
{
    /* Seed stations directly to test execution independently of issue. */
    Instruction program[] = {{
        .opcode = OP_ADDI, .dst = {REG_INT, 1},
        .src = {{REG_INT, 0}, {REG_NONE, 0}},
        .immediate = 5, .target = NO_PC
    }};
    SlotView slots[8];
    Value results[8] = {0};
    Cycle eligible[8] = {0};
    bool occupied[8] = {0};
    CycleEvent events[64] = {0};
    SimError error = {0};
    MemoryConfig memory_config = {
        .backing_bytes = 16, .cache_bytes = 8, .block_bytes = 4,
        .hit_latency = 1, .miss_penalty = 2
    };
    Memory *memory = memory_create(&memory_config, NULL, 0, &error);
    CHECK(memory != NULL);
    SimState sim = {
        .program = program, .program_count = 1,
        /* No new instructions to issue during this test. */
        .next_issue_pc = 1, .next_id = 9,
        .memory = memory,
        .slots = slots, .slot_count = 8, .integer_start = 0,
        .pending_results = results, .eligible_cycle = eligible,
        .occupied_at_start = occupied,
        .events = events, .event_capacity = 64,
        .snapshot = {.cycle = 10}
    };
    for (size_t i = 0; i < 8; ++i) {
        slots[i] = (SlotView){
            .unit = STATION_INT, .slot = i, .status = SLOT_WAITING,
            .id = i + 1, .pc = 0, .opcode = OP_ADDI,
            .operand = {{.value = {.kind = VALUE_INT,
                                   .as.integer_bits = 7}}},
            .execution_cycles_left = 2
        };
    }

    /* 0: ready. The unused second source must not block execution. */
    slots[0].operand[1].producer = 99;
    /* 1: another ready instruction, with latency one. */
    slots[1].execution_cycles_left = 1;
    /* 2: still waiting for a producer. */
    slots[2].operand[0].producer = 99;
    /* 3: no producer tag, but the required value is absent. */
    slots[3].operand[0].value = (Value){0};
    /* 4: ready operands, but not allowed to start until cycle 12. */
    eligible[4] = 12;
    /* 5: held instructions must not run. */
    slots[5].status = SLOT_HELD;
    /* 6: a memory buffer cannot start before its eligible cycle. */
    slots[6].unit = BUFFER_LOAD;
    eligible[6] = 12;
    /* 7: a completed instruction must not execute again. */
    slots[7].status = SLOT_WAITING_FOR_CDB;
    results[7] = (Value){.kind = VALUE_INT, .as.integer_bits = 42};

    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(slots[0].status == SLOT_EXECUTING);
    CHECK(slots[0].execution_cycles_left == 1);
    CHECK(event_count(&sim, EVENT_EXEC_START, 1) == 1);
    CHECK(slots[1].status == SLOT_WAITING_FOR_CDB);
    CHECK(results[1].kind == VALUE_INT && results[1].as.integer_bits == 12);
    CHECK(event_count(&sim, EVENT_EXEC_START, 2) == 1);
    CHECK(event_count(&sim, EVENT_EXEC_COMPLETE, 2) == 1);
    for (size_t i = 2; i <= 4; ++i) {
        CHECK(slots[i].status == SLOT_WAITING);
        CHECK(slots[i].execution_cycles_left == 2);
        CHECK(event_count(&sim, EVENT_EXEC_START, i + 1) == 0);
    }
    CHECK(slots[5].status == SLOT_HELD);
    CHECK(slots[6].status == SLOT_WAITING);
    CHECK(slots[6].execution_cycles_left == 2);
    CHECK(slots[7].status == SLOT_FREE);
    CHECK(results[7].kind == VALUE_NONE);
    CHECK(event_count(&sim, EVENT_CDB_WRITE, 8) == 1);

    /* Advance the test clock: the two-cycle operation finishes at 11. */
    sim.snapshot.cycle = 11;
    sim.snapshot.event_count = 0;
    CHECK(tomasulo_advance(&sim, &error) == SIM_ADVANCED);
    CHECK(slots[0].status == SLOT_WAITING_FOR_CDB);
    CHECK(results[0].kind == VALUE_INT && results[0].as.integer_bits == 12);
    CHECK(event_count(&sim, EVENT_EXEC_COMPLETE, 1) == 1);
    CHECK(event_count(&sim, EVENT_EXEC_START, 1) == 0);
    CHECK(slots[4].status == SLOT_WAITING);
    CHECK(slots[1].status == SLOT_FREE);
    CHECK(event_count(&sim, EVENT_CDB_WRITE, 2) == 1);

    memory_destroy(memory);
    puts("Execution readiness and timing checks passed.");
    CHECK(test_floating_point() == 0);
    return 0;
}
