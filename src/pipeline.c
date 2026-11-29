#include "sim_internal.h"

SimStepResult pipeline_advance(SimState *sim, SimError *error)
{
    (void)sim;
    /* P5: implement the regular in-order scheduler behind this entry point. */
    sim_error(error, 0, "Regular pipeline mode is pending implementation.");
    return SIM_STEP_ERROR;
}
