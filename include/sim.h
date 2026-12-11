#ifndef TOMASULO_SIM_H
#define TOMASULO_SIM_H

#include "branch.h"
#include "memory.h"

enum { SIM_INTEGER_REGISTERS = 32, SIM_FP_REGISTERS = 32 };

typedef enum { MODE_TOMASULO, MODE_IN_ORDER } SimMode;
typedef enum {
    STATION_FP_ADD, STATION_FP_MUL, STATION_INT, STATION_BRANCH,
    BUFFER_LOAD, BUFFER_STORE, UNIT_COUNT
} UnitKind;

typedef struct {
    SimMode mode;
    Cycle latency[OP_COUNT];
    size_t capacity[UNIT_COUNT];
    size_t queue_capacity;
    MemoryConfig memory;
    BranchCounter initial_branch_counter;
} SimConfig;

typedef struct {
    uint64_t integer[SIM_INTEGER_REGISTERS];
    double fp[SIM_FP_REGISTERS];
    const uint8_t *memory_bytes;
    size_t memory_count;
} SimInitialState;

typedef struct {
    RegisterRef reg;
    Value value;                       /* Last written value. */
    InstructionId producer;           /* NO_INSTRUCTION_ID when register is ready. */
} RegisterView;

typedef struct {
    Value value;                       /* VALUE_NONE while awaiting a producer. */
    InstructionId producer;           /* NO_INSTRUCTION_ID for ready or unused. */
} OperandView;

typedef struct {
    Pc pc;
    Instruction instruction;
} QueueEntryView;

typedef enum {
    SLOT_FREE, SLOT_HELD, SLOT_WAITING, SLOT_EXECUTING, SLOT_WAITING_FOR_CDB
} SlotStatus;

typedef struct {
    UnitKind unit;
    size_t slot;                       /* Zero-based within the unit or buffer. */
    SlotStatus status;
    InstructionId id;
    Pc pc;
    Opcode opcode;
    OperandView operand[2];            /* Vj/Vk values and Qj/Qk producer tags. */
    bool address_known;
    Address address;
    Cycle execution_cycles_left;
} SlotView;

typedef enum {
    EVENT_ISSUE, EVENT_HELD, EVENT_RELEASE, EVENT_ISSUE_STALL,
    EVENT_EXEC_START, EVENT_EXEC_COMPLETE, EVENT_CDB_WAIT, EVENT_CDB_WRITE,
    EVENT_MEMORY_WAIT, EVENT_CACHE_ACCESS, EVENT_STORE_COMMIT,
    EVENT_BRANCH_PREDICT, EVENT_BRANCH_RESOLVE, EVENT_FLUSH,
    EVENT_PIPE_IF, EVENT_PIPE_ID, EVENT_PIPE_EX, EVENT_PIPE_MEM, EVENT_PIPE_WB
} CycleEventKind;

typedef enum {
    STALL_NONE, STALL_NO_SLOT, STALL_OPERAND, STALL_MEMORY_ORDER,
    STALL_MEMORY_PORT, STALL_UNRESOLVED_BRANCH, STALL_IN_ORDER
} StallReason;

typedef struct {
    CycleEventKind kind;
    InstructionId id;
    Pc pc;
    StallReason stall;                 /* For ISSUE_STALL and MEMORY_WAIT. */
    union {
        struct { size_t hits, misses; } cache;
        struct { Value value; UnitKind unit; size_t slot; bool station_known; } writeback;
        BranchPrediction prediction;
        BranchResolution resolution;
    } detail;
} CycleEvent;

typedef struct {
    Cycle cycle;
    SimMode mode;
    Pc next_fetch_pc;
    bool halted;
    BranchPrediction pending_branch;   /* id == NO_INSTRUCTION_ID if none. */
    const QueueEntryView *queue;
    size_t queue_count;
    const SlotView *slots;             /* Includes free entries. */
    size_t slot_count;
    RegisterView integer[SIM_INTEGER_REGISTERS];
    RegisterView fp[SIM_FP_REGISTERS];
    const CacheLineView *cache;
    size_t cache_count;
    size_t cache_block_bytes;
    const CycleEvent *events;
    size_t event_count;
} CycleSnapshot;

typedef struct SimState SimState;

typedef enum { SIM_ADVANCED, SIM_HALTED, SIM_STEP_ERROR } SimStepResult;

/* Copies config, program, and initial state. NULL initial means zero-filled. */
SimState *sim_create(const SimConfig *config, const Program *program,
                     const SimInitialState *initial, SimError *error);
void sim_destroy(SimState *sim);
/* Restores initial conditions, including predictor counters and a cold cache. */
bool sim_reset(SimState *sim, SimError *error);
/* Advances one cycle. SIM_HALTED may return the final advanced cycle. */
SimStepResult sim_step(SimState *sim, SimError *error);
/* Read-only borrowed view, including cycle zero. Expires on step/reset/destroy. */
const CycleSnapshot *sim_snapshot(const SimState *sim);
/* Copies final or intermediate backing-memory bytes for verification. */
bool sim_read_memory(const SimState *sim, Address address, uint8_t *out, size_t count);

#endif
