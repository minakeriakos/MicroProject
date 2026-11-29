#include "memory_internal.h"

bool cache_geometry_valid(const MemoryConfig *config)
{
    /* P3: add lookup, line allocation, replacement and write policy here. */
    return config->cache_bytes > 0 && config->block_bytes > 0 &&
           config->cache_bytes % config->block_bytes == 0 &&
           config->hit_latency > 0;
}
