#ifndef TOMASULO_MEMORY_H
#define TOMASULO_MEMORY_H

#include "isa.h"

typedef uint64_t Address;
typedef enum { MEM_LOAD, MEM_STORE } MemoryKind;

typedef struct {
    size_t backing_bytes;
    size_t cache_bytes;
    size_t block_bytes;
    Cycle hit_latency;
    Cycle miss_penalty;
} MemoryConfig;

typedef struct {
    InstructionId id;
    MemoryKind kind;
    Address address;
    uint8_t width;                   /* Four or eight bytes. */
    bool address_known;
    bool access_complete;            /* Load captured its bytes or store committed. */
} MemoryOpView;

typedef struct {
    MemoryOpView op;
    Opcode opcode;                   /* Determines width and interpretation. */
    Value store_value;               /* VALUE_NONE on loads. */
    Cycle instruction_latency;
} MemoryRequest;

typedef struct {
    InstructionId id;
    MemoryKind kind;
    Value load_value;                /* VALUE_NONE on stores. */
    size_t blocks_hit;
    size_t blocks_missed;
} MemoryCompletion;

typedef struct {
    bool valid;
    Address block_base;
    const uint8_t *bytes;            /* block_bytes bytes when valid, NULL otherwise. */
} CacheLineView;

typedef struct Memory Memory;

/* Copies initial bytes into zero-filled backing memory and starts with a cold cache. */
Memory *memory_create(const MemoryConfig *config, const uint8_t *initial_bytes,
                      size_t initial_count, SimError *error);
void memory_destroy(Memory *memory);

/* Computes base + signed byte offset and checks the entire access range. */
bool memory_effective_address(uint64_t base, int64_t offset, uint8_t width,
                              size_t backing_bytes, Address *out, SimError *error);
/* True only if the candidate has an address and no older conflicting access. */
bool memory_order_allows(const MemoryOpView *candidate,
                         const MemoryOpView *active, size_t active_count);

typedef enum { MEM_STARTED, MEM_PORT_BUSY, MEM_START_ERROR } MemoryStart;
typedef enum { MEM_NO_COMPLETION, MEM_COMPLETED, MEM_COMPLETION_ERROR } MemoryPoll;

/* Caller checks operands and ordering first. Starts only when the port is free. */
MemoryStart memory_begin(Memory *memory, const MemoryRequest *request,
                         Cycle cycle, SimError *error);
/* Call once at the start of every simulated cycle, before starting a new request. */
MemoryPoll memory_poll(Memory *memory, Cycle cycle, MemoryCompletion *out,
                       SimError *error);

/* Read-only views. Cache bytes are borrowed until the next memory mutation. */
size_t memory_cache_line_count(const Memory *memory);
bool memory_cache_line(const Memory *memory, size_t index, CacheLineView *out);
bool memory_read_bytes(const Memory *memory, Address address, uint8_t *out, size_t count);

#endif
