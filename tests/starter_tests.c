#include "starter.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static int check_memory_and_branch(void)
{
    SimError error = {0};
    Address address;
    CHECK(memory_effective_address(16, -4, 8, 64, &address, &error));
    CHECK(address == 12);
    CHECK(!memory_effective_address(0, -1, 8, 64, &address, &error));
    CHECK(!memory_effective_address(63, 0, 4, 64, &address, &error));

    MemoryOpView older = {.id = 1, .kind = MEM_LOAD, .address = 12, .width = 8,
                          .address_known = true};
    MemoryOpView younger = {.id = 2, .kind = MEM_STORE, .address = 16, .width = 4,
                            .address_known = true};
    CHECK(!memory_order_allows(&younger, &older, 1));
    older.access_complete = true;
    CHECK(memory_order_allows(&younger, &older, 1));

    BranchPrediction predicted = branch_predict(BR_WEAKLY_NOT_TAKEN, 4, 3, 1, 4);
    BranchResolution actual = branch_resolve(BR_WEAKLY_NOT_TAKEN, &predicted, true);
    CHECK(actual.mispredicted && actual.redirect && actual.correct_next == 1);
    CHECK(actual.updated_counter == BR_WEAKLY_TAKEN);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    CHECK(check_memory_and_branch() == 0);
    SimError error = {0};
    CHECK(program_load_file(argv[2], &error) == NULL && error.source_line == 3);
    Program *program = program_load_file(argv[1], &error);
    CHECK(program != NULL && program_instruction_count(program) == 2);
    CHECK(program_instruction_at(program, 0)->immediate == 15);

    SimConfig config = starter_config();
    SimState *sim = sim_create(&config, program, NULL, &error);
    program_destroy(program);
    CHECK(sim != NULL);
    CHECK(sim_snapshot(sim)->cycle == 0 && sim_snapshot(sim)->queue_count == 2);
    CHECK(sim_step(sim, &error) == SIM_ADVANCED);
    CHECK(sim_snapshot(sim)->integer[1].producer == 1);
    for (int cycle = 2; cycle <= 5; ++cycle) {
        CHECK(sim_step(sim, &error) == SIM_ADVANCED);
    }
    CHECK(sim_step(sim, &error) == SIM_HALTED);
    CHECK(sim_snapshot(sim)->cycle == 6);
    CHECK(sim_snapshot(sim)->integer[1].value.as.integer_bits == 15);
    CHECK(sim_snapshot(sim)->integer[2].value.as.integer_bits == 12);
    CHECK(sim_reset(sim, &error));
    CHECK(sim_snapshot(sim)->cycle == 0 && sim_snapshot(sim)->queue_count == 2);
    CHECK(sim_snapshot(sim)->integer[2].value.as.integer_bits == 0);
    CHECK(!sim_snapshot(sim)->cache[0].valid);
    sim_destroy(sim);
    return 0;
}
