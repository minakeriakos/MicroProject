#include "memory_internal.h"
#include "sim_internal.h"

#include <stdlib.h>
#include <string.h>

struct Memory {
    MemoryConfig config;
    uint8_t *bytes;
    Cache *cache;
    bool transaction_pending;
    Cycle completion_cycle;
    MemoryRequest pending_request;
    MemoryCompletion pending_completion;
    uint8_t pending_store_bytes[8];
};

static bool memory_opcode_shape(Opcode opcode, MemoryKind kind, uint8_t *width,
                                bool *floating, bool *sign_extend)
{
    switch (opcode) {
    case OP_LW: *width = 4; *floating = false; *sign_extend = true; break;
    case OP_LD: *width = 8; *floating = false; *sign_extend = false; break;
    case OP_L_S: *width = 4; *floating = true; *sign_extend = false; break;
    case OP_L_D: *width = 8; *floating = true; *sign_extend = false; break;
    case OP_SW: *width = 4; *floating = false; *sign_extend = false; break;
    case OP_SD: *width = 8; *floating = false; *sign_extend = false; break;
    case OP_S_S: *width = 4; *floating = true; *sign_extend = false; break;
    case OP_S_D: *width = 8; *floating = true; *sign_extend = false; break;
    default: return false;
    }

    bool load_opcode = opcode == OP_LW || opcode == OP_LD ||
                       opcode == OP_L_S || opcode == OP_L_D;
    return load_opcode ? kind == MEM_LOAD : kind == MEM_STORE;
}

static uint64_t read_little_endian(const uint8_t *bytes, uint8_t width)
{
    uint64_t value = 0;
    for (uint8_t i = 0; i < width; ++i) {
        value |= (uint64_t)bytes[i] << (8 * i);
    }
    return value;
}

static void write_little_endian(uint8_t *bytes, uint64_t value, uint8_t width)
{
    for (uint8_t i = 0; i < width; ++i) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

static bool encode_store_value(const MemoryRequest *request, uint8_t width,
                               bool floating, uint8_t bytes[8])
{
    if (floating) {
        if (request->store_value.kind != VALUE_FP) {
            return false;
        }
        if (width == 4) {
            float value = (float)request->store_value.as.fp;
            uint32_t bits;
            memcpy(&bits, &value, sizeof bits);
            write_little_endian(bytes, bits, width);
        } else {
            uint64_t bits;
            memcpy(&bits, &request->store_value.as.fp, sizeof bits);
            write_little_endian(bytes, bits, width);
        }
        return true;
    }
    if (request->store_value.kind != VALUE_INT) {
        return false;
    }
    write_little_endian(bytes, request->store_value.as.integer_bits, width);
    return true;
}

static Value decode_load_value(const uint8_t bytes[8], uint8_t width,
                               bool floating, bool sign_extend)
{
    Value value = {0};
    uint64_t bits = read_little_endian(bytes, width);
    if (floating && width == 4) {
        uint32_t single_bits = (uint32_t)bits;
        float single;
        memcpy(&single, &single_bits, sizeof single);
        value.kind = VALUE_FP;
        value.as.fp = single;
    } else if (floating) {
        value.kind = VALUE_FP;
        memcpy(&value.as.fp, &bits, sizeof bits);
    } else {
        value.kind = VALUE_INT;
        if (sign_extend && (bits & UINT64_C(0x80000000))) {
            bits |= UINT64_C(0xffffffff00000000);
        }
        value.as.integer_bits = bits;
    }
    return value;
}

static bool cycle_add(Cycle left, Cycle right, Cycle *result)
{
    if (right > UINT64_MAX - left) {
        return false;
    }
    *result = left + right;
    return true;
}

static bool cycle_multiply(Cycle left, Cycle right, Cycle *result)
{
    if (right && left > UINT64_MAX / right) {
        return false;
    }
    *result = left * right;
    return true;
}

Memory *memory_create(const MemoryConfig *config, const uint8_t *initial_bytes,
                      size_t initial_count, SimError *error)
{
    if (!config || !config->backing_bytes || !cache_geometry_valid(config) ||
        initial_count > config->backing_bytes || (initial_count && !initial_bytes)) {
        sim_error(error, 0, "Invalid backing-memory size, preload or cache geometry.");
        return NULL;
    }
    Memory *memory = calloc(1, sizeof *memory);
    if (!memory) {
        sim_error(error, 0, "Could not allocate the memory subsystem.");
        return NULL;
    }
    memory->config = *config;
    memory->bytes = calloc(config->backing_bytes, 1);
    if (!memory->bytes) {
        sim_error(error, 0, "Could not allocate backing memory.");
        memory_destroy(memory);
        return NULL;
    }
    memory->cache = cache_create(config, error);
    if (!memory->cache) {
        memory_destroy(memory);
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
        cache_destroy(memory->cache);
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
    if (!memory || !request) {
        sim_error(error, 0, "A memory subsystem and request are required.");
        return MEM_START_ERROR;
    }
    if (memory->transaction_pending) {
        return MEM_PORT_BUSY;
    }

    uint8_t width;
    bool floating;
    bool sign_extend;
    if (!request->op.id || !request->op.address_known ||
        request->op.access_complete ||
        !memory_opcode_shape(request->opcode, request->op.kind, &width, &floating,
                             &sign_extend) ||
        request->op.width != width || !request->instruction_latency ||
        request->op.address > memory->config.backing_bytes ||
        width > memory->config.backing_bytes - request->op.address) {
        sim_error(error, 0, "Invalid memory request, opcode, latency or address.");
        return MEM_START_ERROR;
    }

    uint8_t store_bytes[8] = {0};
    if (request->op.kind == MEM_STORE &&
        !encode_store_value(request, width, floating, store_bytes)) {
        sim_error(error, 0, "Store value type does not match the opcode.");
        return MEM_START_ERROR;
    }

    size_t blocks_hit;
    size_t blocks_missed;
    if (!cache_count_accesses(memory->cache, request->op.address, width,
                              &blocks_hit, &blocks_missed)) {
        sim_error(error, 0, "Could not determine cache hit and miss counts.");
        return MEM_START_ERROR;
    }

    Cycle hit_cycles;
    Cycle miss_cycles;
    Cycle duration;
    if (!cycle_multiply(memory->config.hit_latency,
                        (Cycle)(blocks_hit + blocks_missed), &hit_cycles) ||
        !cycle_multiply(memory->config.miss_penalty, (Cycle)blocks_missed,
                        &miss_cycles) ||
        !cycle_add(request->instruction_latency, hit_cycles, &duration) ||
        !cycle_add(duration, miss_cycles, &duration) ||
        !cycle_add(cycle, duration, &memory->completion_cycle)) {
        sim_error(error, 0, "Memory transaction latency overflows the cycle counter.");
        return MEM_START_ERROR;
    }

    memory->pending_request = *request;
    memory->pending_completion = (MemoryCompletion){
        .id = request->op.id,
        .kind = request->op.kind,
        .load_value = {.kind = VALUE_NONE},
        .blocks_hit = blocks_hit,
        .blocks_missed = blocks_missed
    };
    memcpy(memory->pending_store_bytes, store_bytes, sizeof store_bytes);
    memory->transaction_pending = true;
    (void)sign_extend;
    return MEM_STARTED;
}

MemoryPoll memory_poll(Memory *memory, Cycle cycle, MemoryCompletion *out,
                       SimError *error)
{
    if (!memory || !out) {
        sim_error(error, 0, "A memory subsystem and completion output are required.");
        return MEM_COMPLETION_ERROR;
    }
    if (!memory->transaction_pending || cycle < memory->completion_cycle) {
        return MEM_NO_COMPLETION;
    }

    const MemoryRequest *request = &memory->pending_request;

    if (!cache_access_range(memory->cache, request->op.address,
                            request->op.width, memory->bytes,
                            memory->config.backing_bytes, error)) {
        return MEM_COMPLETION_ERROR;
    }

    if (request->op.kind == MEM_STORE) {
        size_t offset = (size_t)request->op.address;
        memcpy(memory->bytes + offset, memory->pending_store_bytes,
               request->op.width);
        if (!cache_write_range(memory->cache, request->op.address,
                               memory->pending_store_bytes, request->op.width,
                               error)) {
            return MEM_COMPLETION_ERROR;
        }
    } else {
        uint8_t width;
        bool floating;
        bool sign_extend;
        (void)memory_opcode_shape(request->opcode, request->op.kind, &width,
                                  &floating, &sign_extend);
        uint8_t bytes[8] = {0};
        memcpy(bytes, memory->bytes + (size_t)request->op.address, width);
        memory->pending_completion.load_value =
            decode_load_value(bytes, width, floating, sign_extend);
    }

    *out = memory->pending_completion;
    memory->transaction_pending = false;
    return MEM_COMPLETED;
}

size_t memory_cache_line_count(const Memory *memory)
{
    return memory ? cache_line_count(memory->cache) : 0;
}

bool memory_cache_line(const Memory *memory, size_t index, CacheLineView *out)
{
    return memory && cache_line(memory->cache, index, out);
}

bool memory_read_bytes(const Memory *memory, Address address, uint8_t *out, size_t count)
{
    if (!memory || address > memory->config.backing_bytes ||
        count > memory->config.backing_bytes - address || (count && !out)) {
        return false;
    }
    if (count) {
        memcpy(out, memory->bytes + (size_t)address, count);
    }
    return true;
}
