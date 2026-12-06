#include "starter.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static SimState *make(const char *path, SimMode mode, SimError *error)
{
    Program *program = program_load_file(path, error);
    if (!program) return NULL;
    SimConfig config = starter_config();
    config.mode = mode;
    SimState *sim = sim_create(&config, program, NULL, error);
    program_destroy(program);
    return sim;
}

static int run(SimState *sim, SimError *error)
{
    SimStepResult r;
    int guard = 0;
    do { r = sim_step(sim, error); } while (r == SIM_ADVANCED && ++guard < 10000);
    return r == SIM_HALTED ? 0 : 1;
}

static uint64_t ireg(const SimState *sim, int i)
{
    return sim_snapshot(sim)->integer[i].value.as.integer_bits;
}

/* arithmetic.asm: ADDI R1 / SUBI R2,R1 -> RAW stall, hand-checked 5 cycles. */
static int check_raw_timing(const char *path)
{
    SimError error = {0};
    SimState *sim = make(path, MODE_IN_ORDER, &error);
    CHECK(sim != NULL);
    CHECK(sim_step(sim, &error) == SIM_ADVANCED);               /* c1 issue I1 */
    CHECK(sim_snapshot(sim)->integer[1].producer == 1);
    CHECK(sim_step(sim, &error) == SIM_ADVANCED);               /* c2 exec I1, I2 stalled */
    const CycleSnapshot *v = sim_snapshot(sim);
    bool stalled = false;
    for (size_t i = 0; i < v->event_count; ++i)
        stalled |= v->events[i].kind == EVENT_ISSUE_STALL;   /* NO_SLOT today (1 int slot); OPERAND once P2 allows more */
    CHECK(stalled);
    CHECK(run(sim, &error) == 0);
    CHECK(sim_snapshot(sim)->cycle == 5);
    CHECK(ireg(sim, 1) == 15 && ireg(sim, 2) == 12);
    sim_destroy(sim);
    return 0;
}

/* RAW + WAW through one integer slot: final values must be the younger writes. */
static int check_raw_waw(const char *path)
{
    SimError error = {0};
    SimState *sim = make(path, MODE_IN_ORDER, &error);
    CHECK(sim != NULL);
    CHECK(run(sim, &error) == 0);
    CHECK(ireg(sim, 1) == 9 && ireg(sim, 2) == 7 && ireg(sim, 3) == 3);
    CHECK(sim_snapshot(sim)->integer[1].producer == NO_INSTRUCTION_ID);
    CHECK(sim_reset(sim, &error));
    CHECK(sim_snapshot(sim)->cycle == 0 && ireg(sim, 1) == 0);
    CHECK(run(sim, &error) == 0 && ireg(sim, 1) == 9);          /* reset reruns cleanly */
    sim_destroy(sim);
    return 0;
}

/* Both modes must agree on final architectural state. */
static int check_cross_mode(const char *path)
{
    SimError error = {0};
    SimState *a = make(path, MODE_IN_ORDER, &error);
    SimState *b = make(path, MODE_TOMASULO, &error);
    CHECK(a && b);
    CHECK(run(a, &error) == 0 && run(b, &error) == 0);
    for (int i = 0; i < SIM_INTEGER_REGISTERS; ++i) CHECK(ireg(a, i) == ireg(b, i));
    sim_destroy(a);
    sim_destroy(b);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    CHECK(check_raw_timing(argv[1]) == 0);
    CHECK(check_raw_waw(argv[2]) == 0);
    CHECK(check_cross_mode(argv[1]) == 0);
    return 0;
}