#ifndef TOMASULO_STARTER_H
#define TOMASULO_STARTER_H

#include "sim.h"

/* Defaults for the CLI, GUI and smoke tests. */
SimConfig starter_config(void);
const char *starter_event_name(CycleEventKind kind);

#endif
