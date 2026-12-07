#include "starter.h"

#include <stdio.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static SimState *make(const char *path, const SimConfig *config, SimError *error)
{
    Program *program = program_load_file(path, error);
    if (!program) return NULL;
    SimState *sim = sim_create(config, program, NULL, error);
    program_destroy(program);
    return sim;
}

static uint64_t ireg(const SimState *sim, int i)
{
    return sim_snapshot(sim)->integer[i].value.as.integer_bits;
}

typedef struct {
    size_t resolves, mispredicts, flushes, held_events, predicts, stalls_branch;
    size_t max_held_slots;
    bool tags_touched;          /* A flushed-path register or F2 ever got a producer tag. */
    uint64_t last_issue_id;
    bool ids_increase;
} Tally;

static void tally_cycle(const SimState *sim, Tally *t, bool watch_tags)
{
    const CycleSnapshot *v = sim_snapshot(sim);
    size_t held_slots = 0;
    for (size_t i = 0; i < v->slot_count; ++i)
        if (v->slots[i].status == SLOT_HELD) held_slots++;
    if (held_slots > t->max_held_slots) t->max_held_slots = held_slots;
    if (watch_tags && (v->integer[5].producer || v->fp[2].producer)) t->tags_touched = true;
    for (size_t i = 0; i < v->event_count; ++i) {
        const CycleEvent *e = &v->events[i];
        switch (e->kind) {
        case EVENT_BRANCH_RESOLVE:
            t->resolves++;
            if (e->detail.resolution.mispredicted) t->mispredicts++;
            break;
        case EVENT_BRANCH_PREDICT: t->predicts++; break;
        case EVENT_FLUSH: t->flushes++; break;
        case EVENT_HELD: t->held_events++; break;
        case EVENT_ISSUE_STALL:
            if (e->stall == STALL_UNRESOLVED_BRANCH) t->stalls_branch++;
            break;
        default: break;
        }
    }
}

static int run(SimState *sim, Tally *t, bool watch_tags, SimError *error)
{
    t->ids_increase = true;
    SimStepResult r;
    int guard = 0;
    do {
        r = sim_step(sim, error);
        tally_cycle(sim, t, watch_tags);
    } while (r == SIM_ADVANCED && ++guard < 1000);
    return r == SIM_HALTED ? 0 : 1;
}

/* Predictor learns per PC: miss, hit, miss over three iterations. */
static int check_loop(const char *path)
{
    SimError error = {0};
    SimConfig config = starter_config();
    config.capacity[STATION_INT] = 4;
    SimState *sim = make(path, &config, &error);
    CHECK(sim != NULL);
    Tally t = {0};
    CHECK(run(sim, &t, false, &error) == 0);
    CHECK(ireg(sim, 1) == 3 && ireg(sim, 3) == 9);
    CHECK(t.resolves == 3 && t.predicts == 3);
    CHECK(t.mispredicts == 2);              /* WNT->taken miss, then T hit, then NT miss */
    CHECK(t.flushes == 2);                  /* one held instruction per miss */
    CHECK(t.stalls_branch >= 1);            /* BNE behind a pending BNE waits */
    for (int i = 0; i < SIM_INTEGER_REGISTERS; ++i)
        CHECK(sim_snapshot(sim)->integer[i].producer == NO_INSTRUCTION_ID);

    /* Reset restores predictor state: the same trace repeats. */
    CHECK(sim_reset(sim, &error));
    Tally again = {0};
    CHECK(run(sim, &again, false, &error) == 0);
    CHECK(again.mispredicts == 2 && again.flushes == 2 && ireg(sim, 1) == 3);
    sim_destroy(sim);
    return 0;
}

/* A held wrong-path store and register writers vanish without side effects. */
static int check_flush(const char *path)
{
    SimError error = {0};
    SimConfig config = starter_config();
    config.capacity[STATION_INT] = 4;
    config.latency[OP_ADDI] = 3;            /* keep the branch waiting while paths are held */
    SimState *sim = make(path, &config, &error);
    CHECK(sim != NULL);
    Tally t = {0};
    CHECK(run(sim, &t, true, &error) == 0);
    CHECK(t.mispredicts == 1 && t.resolves == 1);
    CHECK(t.held_events == 3 && t.flushes == 3);   /* S.D, ADDI R5, ADDI R6 each reported once */
    CHECK(t.max_held_slots == 3);
    CHECK(!t.tags_touched);
    CHECK(ireg(sim, 5) == 0 && ireg(sim, 6) == 1);
    uint8_t bytes[8] = {0};
    CHECK(sim_read_memory(sim, 0, bytes, 8));
    for (int i = 0; i < 8; ++i) CHECK(bytes[i] == 0);
    sim_destroy(sim);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    CHECK(check_loop(argv[1]) == 0);
    CHECK(check_flush(argv[2]) == 0);
    puts("branch recovery tests passed");
    return 0;
}
