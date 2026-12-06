#ifndef TOMASULO_MEMORY_INTERNAL_H
#define TOMASULO_MEMORY_INTERNAL_H

#include "memory.h"

typedef struct Cache Cache;

bool cache_geometry_valid(const MemoryConfig *config);
Cache *cache_create(const MemoryConfig *config, SimError *error);
void cache_destroy(Cache *cache);
size_t cache_line_count(const Cache *cache);
bool cache_line(const Cache *cache, size_t index, CacheLineView *out);
bool cache_count_accesses(const Cache *cache, Address address, uint8_t width,
                          size_t *hits, size_t *misses);
bool cache_access_range(Cache *cache, Address address, uint8_t width,
                        const uint8_t *backing_bytes, size_t backing_size,
                        SimError *error);
bool cache_write_range(Cache *cache, Address address, const uint8_t *bytes,
                       uint8_t width, SimError *error);

#endif
