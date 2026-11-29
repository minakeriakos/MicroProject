#include "starter.h"

#include <inttypes.h>
#include <stdio.h>

static int report_error(const SimError *error)
{
    if (error->source_line) {
        fprintf(stderr, "Line %zu: ", error->source_line);
    }
    fprintf(stderr, "%s\n", error->message);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: tomasulo_cli <assembly-file>\n");
        return 2;
    }
    SimError error = {0};
    Program *program = program_load_file(argv[1], &error);
    if (!program) {
        return report_error(&error);
    }
    SimConfig config = starter_config();
    SimState *sim = sim_create(&config, program, NULL, &error);
    program_destroy(program);
    if (!sim) {
        return report_error(&error);
    }

    SimStepResult result;
    do {
        result = sim_step(sim, &error);
        const CycleSnapshot *view = sim_snapshot(sim);
        for (size_t i = 0; i < view->event_count; ++i) {
            const CycleEvent *event = &view->events[i];
            printf("Cycle %" PRIu64 " | %s | PC %zu\n", view->cycle,
                   starter_event_name(event->kind), event->pc);
        }
    } while (result == SIM_ADVANCED);

    if (result == SIM_STEP_ERROR) {
        sim_destroy(sim);
        return report_error(&error);
    }
    const CycleSnapshot *view = sim_snapshot(sim);
    for (size_t i = 0; i < SIM_INTEGER_REGISTERS; ++i) {
        printf("R%zu = %" PRIu64 "\n", i, view->integer[i].value.as.integer_bits);
    }
    sim_destroy(sim);
    return 0;
}
