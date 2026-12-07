#include "starter.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    SimError error = {0};
    Program *program = program_load_file(argv[1], &error);
    CHECK(program != NULL);

    uint8_t initial_bytes[16] = {
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11
    };
    SimInitialState initial = {
        .memory_bytes = initial_bytes,
        .memory_count = sizeof initial_bytes
    };
    SimConfig config = starter_config();
    config.memory.backing_bytes = sizeof initial_bytes;
    config.memory.cache_bytes = 16;
    config.memory.block_bytes = 8;
    config.memory.hit_latency = 1;
    config.memory.miss_penalty = 2;

    SimState *sim = sim_create(&config, program, &initial, &error);
    program_destroy(program);
    CHECK(sim != NULL);

    size_t order_waits = 0;
    size_t cache_hits = 0;
    size_t cache_misses = 0;
    size_t store_commits = 0;
    size_t cycles = 0;
    while (!sim_snapshot(sim)->halted && cycles < 100) {
        CHECK(sim_step(sim, &error) != SIM_STEP_ERROR);
        const CycleSnapshot *snapshot = sim_snapshot(sim);
        for (size_t i = 0; i < snapshot->event_count; ++i) {
            const CycleEvent *event = &snapshot->events[i];
            if (event->kind == EVENT_MEMORY_WAIT &&
                event->stall == STALL_MEMORY_ORDER) {
                ++order_waits;
            } else if (event->kind == EVENT_CACHE_ACCESS) {
                cache_hits += event->detail.cache.hits;
                cache_misses += event->detail.cache.misses;
            } else if (event->kind == EVENT_STORE_COMMIT) {
                ++store_commits;
            }
        }
        ++cycles;
    }

    CHECK(sim_snapshot(sim)->halted);
    CHECK(order_waits > 0);
    CHECK(cache_misses == 1 && cache_hits == 2);
    CHECK(store_commits == 1);
    CHECK(sim_snapshot(sim)->integer[2].value.as.integer_bits ==
          UINT64_C(0x1122334455667788));
    CHECK(sim_snapshot(sim)->integer[3].value.as.integer_bits == 99);

    uint8_t final_bytes[8] = {0};
    CHECK(sim_read_memory(sim, 0, final_bytes, sizeof final_bytes));
    const uint8_t expected_bytes[8] = {99, 0, 0, 0, 0x44, 0x33, 0x22, 0x11};
    CHECK(memcmp(final_bytes, expected_bytes, sizeof final_bytes) == 0);

    sim_destroy(sim);
    puts("Tomasulo memory issue, ordering and completion checks passed.");
    return 0;
}
