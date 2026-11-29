#include "memory_internal.h"
#include "sim_internal.h"

#include <stdlib.h>
#include <string.h>

struct Memory {
    MemoryConfig config;
    uint8_t *bytes;
};

Memory *memory_create(const MemoryConfig *config, const uint8_t *initial_bytes,
                      size_t initial_count, SimError *error)
{
    if (!config || !config->backing_bytes || !cache_geometry_valid(config) ||
        initial_count > config->backing_bytes || (initial_count && !initial_bytes)) {
        sim_error(error, 0, "Invalid backing-memory size, preload or cache geometry.");
        return NULL;
    }
    Memory *memory = malloc(sizeof *memory);
    if (!memory) {
        sim_error(error, 0, "Could not allocate the memory subsystem.");
        return NULL;
    }
    memory->config = *config;
    memory->bytes = calloc(config->backing_bytes, 1);
    if (!memory->bytes) {
        free(memory);
        sim_error(error, 0, "Could not allocate backing memory.");
        return NULL;
    }
    if (initial_count) {
        memcpy(memory->bytes, initial_bytes, initial_count);
    }
    return memory;
}

void memory_destroy(Memory *memory)
{
    if (memory) {
        free(memory->bytes);
        free(memory);
    }
}

bool memory_effective_address(uint64_t base, int64_t offset, uint8_t width,
                              size_t backing_bytes, Address *out, SimError *error)
{
    uint64_t magnitude = offset < 0 ? UINT64_C(0) - (uint64_t)offset : (uint64_t)offset;
    if ((offset < 0 && magnitude > base) || (offset >= 0 && magnitude > UINT64_MAX - base)) {
        sim_error(error, 0, "Effective address overflow or underflow.");
        return false;
    }
    uint64_t address = offset < 0 ? base - magnitude : base + magnitude;
    if ((width != 4 && width != 8) || address > backing_bytes || width > backing_bytes - address) {
        sim_error(error, 0, "Memory access extends outside backing memory.");
        return false;
    }
    *out = address;
    return true;
}

static bool overlaps(const MemoryOpView *a, const MemoryOpView *b)
{
    if (a->address <= b->address) {
        return b->address - a->address < a->width;
    }
    return a->address - b->address < b->width;
}

bool memory_order_allows(const MemoryOpView *candidate,
                         const MemoryOpView *active, size_t active_count)
{
    if (!candidate->address_known) {
        return false;
    }
    for (size_t i = 0; i < active_count; ++i) {
        const MemoryOpView *older = &active[i];
        if (older->id >= candidate->id || older->access_complete ||
            (candidate->kind == MEM_LOAD && older->kind == MEM_LOAD)) {
            continue;
        }
        if (!older->address_known || overlaps(older, candidate)) {
            return false;
        }
    }
    return true;
}

MemoryStart memory_begin(Memory *memory, const MemoryRequest *request,
                         Cycle cycle, SimError *error)
{
    (void)memory;
    (void)request;
    (void)cycle;
    /* P3: schedule cache accesses and populate a pending completion. */
    sim_error(error, 0, "Timed cache transactions are pending implementation.");
    return MEM_START_ERROR;
}

MemoryPoll memory_poll(Memory *memory, Cycle cycle, MemoryCompletion *out,
                       SimError *error)
{
    (void)memory;
    (void)cycle;
    (void)out;
    (void)error;
    return MEM_NO_COMPLETION;
}

size_t memory_cache_line_count(const Memory *memory)
{
    return memory->config.cache_bytes / memory->config.block_bytes;
}

bool memory_cache_line(const Memory *memory, size_t index, CacheLineView *out)
{
    if (index >= memory_cache_line_count(memory)) {
        return false;
    }
    *out = (CacheLineView){0}; /* All lines remain cold until P3 wires transactions. */
    return true;
}

bool memory_read_bytes(const Memory *memory, Address address, uint8_t *out, size_t count)
{
    if (address > memory->config.backing_bytes ||
        count > memory->config.backing_bytes - address || (count && !out)) {
        return false;
    }
    if (count) {
        memcpy(out, memory->bytes + (size_t)address, count);
    }
    return true;
}
