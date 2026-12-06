#include "memory_internal.h"
#include "sim_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    bool valid;
    Address block_base;
} CacheLine;

struct Cache {
    MemoryConfig config;
    CacheLine *lines;
    uint8_t *bytes;
    size_t *lru;
    size_t line_count;
    size_t lru_count;
};

bool cache_geometry_valid(const MemoryConfig *config)
{
    return config && config->cache_bytes > 0 && config->block_bytes > 0 &&
           config->cache_bytes % config->block_bytes == 0 &&
           config->hit_latency > 0;
}

Cache *cache_create(const MemoryConfig *config, SimError *error)
{
    if (!cache_geometry_valid(config)) {
        sim_error(error, 0, "Invalid cache geometry or hit latency.");
        return NULL;
    }

    Cache *cache = calloc(1, sizeof *cache);
    if (!cache) {
        sim_error(error, 0, "Could not allocate the cache.");
        return NULL;
    }
    cache->config = *config;
    cache->line_count = config->cache_bytes / config->block_bytes;
    if (cache->line_count > SIZE_MAX / sizeof *cache->lines ||
        cache->line_count > SIZE_MAX / sizeof *cache->lru) {
        sim_error(error, 0, "Cache geometry exceeds addressable storage.");
        cache_destroy(cache);
        return NULL;
    }
    cache->lines = calloc(cache->line_count, sizeof *cache->lines);
    cache->bytes = malloc(config->cache_bytes);
    cache->lru = malloc(cache->line_count * sizeof *cache->lru);
    if (!cache->lines || !cache->bytes || !cache->lru) {
        sim_error(error, 0, "Could not allocate cache lines.");
        cache_destroy(cache);
        return NULL;
    }
    return cache;
}

void cache_destroy(Cache *cache)
{
    if (cache) {
        free(cache->lru);
        free(cache->bytes);
        free(cache->lines);
        free(cache);
    }
}

size_t cache_line_count(const Cache *cache)
{
    return cache ? cache->line_count : 0;
}

bool cache_line(const Cache *cache, size_t index, CacheLineView *out)
{
    if (!cache || !out || index >= cache->line_count) {
        return false;
    }
    const CacheLine *line = &cache->lines[index];
    *out = (CacheLineView){
        .valid = line->valid,
        .block_base = line->valid ? line->block_base : 0,
        .bytes = line->valid
                     ? cache->bytes + index * cache->config.block_bytes
                     : NULL
    };
    return true;
}

static size_t find_line(const Cache *cache, Address block_base)
{
    for (size_t i = 0; i < cache->line_count; ++i) {
        if (cache->lines[i].valid &&
            cache->lines[i].block_base == block_base) {
            return i;
        }
    }
    return SIZE_MAX;
}

static size_t choose_line(const Cache *cache)
{
    for (size_t i = 0; i < cache->line_count; ++i) {
        if (!cache->lines[i].valid) {
            return i;
        }
    }
    return cache->lru_count ? cache->lru[0] : SIZE_MAX;
}

static void touch_line(Cache *cache, size_t line)
{
    size_t position = 0;
    while (position < cache->lru_count && cache->lru[position] != line) {
        ++position;
    }
    if (position < cache->lru_count) {
        for (size_t i = position + 1; i < cache->lru_count; ++i) {
            cache->lru[i - 1] = cache->lru[i];
        }
        --cache->lru_count;
    }
    cache->lru[cache->lru_count++] = line;
}

bool cache_count_accesses(const Cache *cache, Address address, uint8_t width,
                          size_t *hits, size_t *misses)
{
    if (!cache || !width || !hits || !misses ||
        address > UINT64_MAX - (width - 1)) {
        return false;
    }

    Address block = address - address % cache->config.block_bytes;
    Address last_address = address + width - 1;
    Address last_block =
        last_address - last_address % cache->config.block_bytes;
    *hits = 0;
    *misses = 0;
    for (;;) {
        if (find_line(cache, block) == SIZE_MAX) {
            ++*misses;
        } else {
            ++*hits;
        }
        if (block == last_block) {
            break;
        }
        block += cache->config.block_bytes;
    }
    return true;
}

static bool access_block(Cache *cache, Address block_base,
                         const uint8_t *backing_bytes, size_t backing_size,
                         SimError *error)
{
    size_t line = find_line(cache, block_base);
    if (line == SIZE_MAX) {
        line = choose_line(cache);
        if (line == SIZE_MAX || block_base >= backing_size) {
            sim_error(error, 0, "Cache access is outside backing memory.");
            return false;
        }
        cache->lines[line] = (CacheLine){.valid = true,
                                         .block_base = block_base};
        uint8_t *line_bytes =
            cache->bytes + line * cache->config.block_bytes;
        memset(line_bytes, 0, cache->config.block_bytes);
        size_t available = backing_size - (size_t)block_base;
        size_t count = available < cache->config.block_bytes
                           ? available
                           : cache->config.block_bytes;
        memcpy(line_bytes, backing_bytes + (size_t)block_base, count);
    }
    touch_line(cache, line);
    return true;
}

bool cache_access_range(Cache *cache, Address address, uint8_t width,
                        const uint8_t *backing_bytes, size_t backing_size,
                        SimError *error)
{
    if (!cache || !backing_bytes || !width ||
        address > backing_size || width > backing_size - address ||
        address > UINT64_MAX - (width - 1)) {
        sim_error(error, 0, "Invalid cache access range.");
        return false;
    }

    Address block = address - address % cache->config.block_bytes;
    Address last_address = address + width - 1;
    Address last_block =
        last_address - last_address % cache->config.block_bytes;
    for (;;) {
        if (!access_block(cache, block, backing_bytes, backing_size, error)) {
            return false;
        }
        if (block == last_block) {
            break;
        }
        block += cache->config.block_bytes;
    }
    return true;
}

bool cache_write_range(Cache *cache, Address address, const uint8_t *bytes,
                       uint8_t width, SimError *error)
{
    if (!cache || !bytes || !width ||
        address > UINT64_MAX - (width - 1)) {
        sim_error(error, 0, "Invalid cache write range.");
        return false;
    }

    for (uint8_t i = 0; i < width; ++i) {
        Address byte_address = address + i;
        Address block_base =
            byte_address - byte_address % cache->config.block_bytes;
        size_t line = find_line(cache, block_base);
        if (line != SIZE_MAX) {
            size_t offset = (size_t)(byte_address - block_base);
            cache->bytes[line * cache->config.block_bytes + offset] = bytes[i];
        }
    }
    return true;
}
