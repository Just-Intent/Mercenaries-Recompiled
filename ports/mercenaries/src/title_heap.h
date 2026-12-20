#ifndef MERC_TITLE_HEAP_H
#define MERC_TITLE_HEAP_H
/*
 * The title's ordinary heap (RtlAllocateHeap and Lua's allocator).
 *
 * The retail Xbox CRT heap is initialized over the first 1 MiB allocation at
 * XBOX_HEAP_BASE. Its lifted RtlAllocateHeap implementation is exceptionally
 * dependent on x86 flags and packed heap metadata, and eventually rejects a
 * valid 12-byte allocation during audio startup. Keep the retail heap object
 * and its first page intact, but manage the remainder as deterministic guest
 * address space derived from the shared runtime memory layout.
 *
 * foundry 0.612: past that arena every object was a lower-bank allocation of
 * its own. Two scripts' worth of Lua objects (a map's and a contract's) filled
 * the lower bank's 16,384 records, so a script failed to load with megabytes
 * free, and left thousands of holes between the bank's large blocks. The heap
 * grows by chunks now. Each region (the arena or a chunk) has a tag for every
 * 16 bytes, kept in host memory: a block's size in its first tag, and again in
 * its last for the neighbour after it. Finding, freeing and joining blocks
 * look at no other block; the free ones are listed by size.
 *
 * Needs XBOX_HEAP_BASE, SRWLOCK, guest_ptr, xbox_HeapAlloc, xbox_HeapTryAlloc
 * and xbox_HeapFree.
 * tools/recomp/test_title_heap.py runs this text: keep to plain C.
 */
#define MERC_HEAP_ARENA_START (XBOX_HEAP_BASE + 0x00001000u)
#define MERC_HEAP_ARENA_END   (XBOX_HEAP_BASE + 0x00100000u)
#define MERC_HEAP_CHUNK 0x40000u          /* what it grows by */
#define MERC_HEAP_CHUNK_LEAST 0x4000u     /* when the lower bank has no room for that */
#define MERC_HEAP_DIRECT 0x10000u         /* this and up: a lower-bank block of its own */
#define MERC_HEAP_BINS 48u                /* 1 to 31 tags one by one, then by powers of two */
#define MERC_HEAP_USED 0x80000000u
#define MERC_HEAP_ZERO_MEMORY 0x00000008u
#define MERC_HEAP_REALLOC_IN_PLACE_ONLY 0x00000010u

typedef struct merc_heap_tag {
    uint32_t size;        /* a block's first tag: its tags, with MERC_HEAP_USED; 0 inside a block */
    uint32_t foot;        /* a block's last tag: its tags */
    uint32_t next;        /* free: the next in its bin, as index + 1; used: the bytes asked for */
    uint32_t prev;        /* free: the one before in its bin, as index + 1 */
} merc_heap_tag;

typedef struct merc_heap_region {
    uint32_t start;
    uint32_t count;       /* tags (16 bytes each) */
    uint32_t live;        /* blocks in use */
    uint32_t requested;   /* a direct block's bytes asked for */
    uint32_t bins[MERC_HEAP_BINS];
    merc_heap_tag *tags;  /* NULL for a direct block */
} merc_heap_region;

static merc_heap_region **g_merc_heap_regions;    /* the arena first */
static uint32_t g_merc_heap_region_count;
static uint32_t g_merc_heap_region_capacity;
static uint32_t g_merc_heap_live;                 /* blocks in use */
static uint32_t g_merc_heap_live_peak;
static uint32_t g_merc_heap_live_bytes;
static uint32_t g_merc_heap_grown_bytes;          /* taken from the lower bank */
static uint32_t g_merc_heap_handle;
static uint8_t g_merc_heap_initialized;
static uint8_t g_merc_heap_oom_reported;
static SRWLOCK g_merc_heap_lock = SRWLOCK_INIT;

static uint32_t merc_heap_aligned_size(uint32_t requested)
{
    uint32_t size = requested == 0u ? 1u : requested;

    if (size > UINT32_MAX - 15u)
        return 0u;
    return (size + 15u) & ~15u;
}

static uint32_t merc_heap_bin(uint32_t size)
{
    uint32_t bin = 31u;

    if (size < 32u)
        return size - 1u;
    while (size >= 64u) {
        size >>= 1;
        ++bin;
    }
    return bin;
}

static void merc_heap_list(merc_heap_region *region, uint32_t index, uint32_t size)
{
    merc_heap_tag *tag = &region->tags[index];
    const uint32_t bin = merc_heap_bin(size);

    tag->size = size;
    tag->prev = 0u;
    tag->next = region->bins[bin];
    region->tags[index + size - 1u].foot = size;
    if (tag->next != 0u)
        region->tags[tag->next - 1u].prev = index + 1u;
    region->bins[bin] = index + 1u;
}

static void merc_heap_unlist(merc_heap_region *region, uint32_t index)
{
    merc_heap_tag *tag = &region->tags[index];

    if (tag->next != 0u)
        region->tags[tag->next - 1u].prev = tag->prev;
    if (tag->prev != 0u)
        region->tags[tag->prev - 1u].next = tag->next;
    else
        region->bins[merc_heap_bin(tag->size)] = tag->next;
}

static void merc_heap_count_used(uint32_t size)
{
    ++g_merc_heap_live;
    if (g_merc_heap_live > g_merc_heap_live_peak)
        g_merc_heap_live_peak = g_merc_heap_live;
    g_merc_heap_live_bytes += size * 16u;
}

/* The block at `index` becomes one of `size` tags in use; what's left of the
 * `have` tags there is free. */
static void merc_heap_use(merc_heap_region *region, uint32_t index, uint32_t have,
                          uint32_t size, uint32_t requested)
{
    merc_heap_tag *tag = &region->tags[index];

    if (have > size)
        merc_heap_list(region, index + size, have - size);
    tag->size = size | MERC_HEAP_USED;
    tag->next = requested;
    tag->prev = 0u;
    region->tags[index + size - 1u].foot = size;
}

static uint32_t merc_heap_take(merc_heap_region *region, uint32_t size, uint32_t requested)
{
    uint32_t bin;

    if (region->tags == NULL || size > region->count)
        return 0u;
    for (bin = merc_heap_bin(size); bin < MERC_HEAP_BINS; ++bin) {
        uint32_t at = region->bins[bin];

        while (at != 0u && region->tags[at - 1u].size < size)
            at = region->tags[at - 1u].next;
        if (at != 0u) {
            const uint32_t have = region->tags[at - 1u].size;

            merc_heap_unlist(region, at - 1u);
            merc_heap_use(region, at - 1u, have, size, requested);
            ++region->live;
            merc_heap_count_used(size);
            return region->start + (at - 1u) * 16u;
        }
    }
    return 0u;
}

/* The table and the tags are host bookkeeping, not guest RAM. */
static merc_heap_region *merc_heap_add_region(uint32_t start, uint32_t bytes, uint32_t tagged)
{
    merc_heap_region *region;

    if (g_merc_heap_region_count == g_merc_heap_region_capacity) {
        const uint32_t capacity = g_merc_heap_region_capacity == 0u ? 64u : g_merc_heap_region_capacity * 2u;
        merc_heap_region **regions = (merc_heap_region **)realloc(
            g_merc_heap_regions, (size_t)capacity * sizeof(*regions));

        if (regions == NULL)
            return NULL;
        g_merc_heap_regions = regions;
        g_merc_heap_region_capacity = capacity;
    }
    region = (merc_heap_region *)calloc(1u, sizeof(*region));
    if (region == NULL)
        return NULL;
    region->start = start;
    region->count = bytes / 16u;
    if (tagged != 0u) {
        region->tags = (merc_heap_tag *)calloc(region->count, sizeof(merc_heap_tag));
        if (region->tags == NULL) {
            free(region);
            return NULL;
        }
        merc_heap_list(region, 0u, region->count);
    }
    g_merc_heap_regions[g_merc_heap_region_count] = region;
    ++g_merc_heap_region_count;
    return region;
}

static void merc_heap_drop_region(uint32_t at)
{
    merc_heap_region *region = g_merc_heap_regions[at];
    uint32_t i;

    g_merc_heap_grown_bytes -= region->count * 16u;
    xbox_HeapFree(region->start);
    --g_merc_heap_region_count;
    for (i = at; i < g_merc_heap_region_count; ++i)
        g_merc_heap_regions[i] = g_merc_heap_regions[i + 1u];
    free(region->tags);
    free(region);
}

static void merc_heap_initialize(uint32_t heap)
{
    if (g_merc_heap_initialized)
        return;
    if (merc_heap_add_region(MERC_HEAP_ARENA_START,
                             MERC_HEAP_ARENA_END - MERC_HEAP_ARENA_START, 1u) == NULL)
        return;
    g_merc_heap_handle = heap;
    g_merc_heap_initialized = 1u;

    fprintf(stderr,
            "[RECOMP HEAP] retail heap=%08X manual arena=%08X..%08X (%u bytes)\n",
            heap, MERC_HEAP_ARENA_START, MERC_HEAP_ARENA_END,
            MERC_HEAP_ARENA_END - MERC_HEAP_ARENA_START);
}

/* The region's place in the table holding a block in use at this address, or -1. */
static int32_t merc_heap_find(uint32_t address)
{
    uint32_t i;

    for (i = 0u; i < g_merc_heap_region_count; ++i) {
        merc_heap_region *region = g_merc_heap_regions[i];

        if (address < region->start || address - region->start >= region->count * 16u)
            continue;
        if (region->tags == NULL)
            return address == region->start ? (int32_t)i : -1;
        if (((address - region->start) & 15u) != 0u ||
            (region->tags[(address - region->start) / 16u].size & MERC_HEAP_USED) == 0u)
            return -1;
        return (int32_t)i;
    }
    return -1;
}

static uint32_t merc_heap_capacity_at(uint32_t found, uint32_t address)
{
    merc_heap_region *region = g_merc_heap_regions[found];

    if (region->tags == NULL)
        return region->count * 16u;
    return (region->tags[(address - region->start) / 16u].size & ~MERC_HEAP_USED) * 16u;
}

static uint32_t merc_heap_allocate_locked(
    uint32_t heap, uint32_t flags, uint32_t requested)
{
    const uint32_t capacity = merc_heap_aligned_size(requested);
    uint32_t address = 0u;
    uint32_t i;

    merc_heap_initialize(heap);
    if (capacity == 0u)
        return 0u;

    for (i = 0u; i < g_merc_heap_region_count && address == 0u; ++i)
        address = merc_heap_take(g_merc_heap_regions[i], capacity / 16u, requested);

    if (address == 0u && capacity < MERC_HEAP_DIRECT) {
        uint32_t bytes = MERC_HEAP_CHUNK;

        while (address == 0u && bytes >= MERC_HEAP_CHUNK_LEAST && bytes >= capacity) {
            const uint32_t start = xbox_HeapTryAlloc(bytes, 16u);

            if (start != 0u) {
                merc_heap_region *region = merc_heap_add_region(start, bytes, 1u);

                if (region == NULL) {
                    xbox_HeapFree(start);
                    break;
                }
                g_merc_heap_grown_bytes += bytes;
                address = merc_heap_take(region, capacity / 16u, requested);
            }
            bytes /= 4u;
        }
    }
    if (address == 0u) {
        /* Preserve the ordinary heap's 16-byte alignment: page-aligning these
         * strands sub-page holes and can exhaust guest RAM while megabytes
         * remain free. Contiguous/page allocations use their own kernel path. */
        const uint32_t start = xbox_HeapAlloc(capacity, 16u);

        if (start != 0u) {
            merc_heap_region *region = merc_heap_add_region(start, capacity, 0u);

            if (region == NULL) {
                xbox_HeapFree(start);
            } else {
                region->live = 1u;
                region->requested = requested;
                g_merc_heap_grown_bytes += capacity;
                merc_heap_count_used(capacity / 16u);
                address = start;
            }
        }
    }
    if (address != 0u) {
        if ((flags & MERC_HEAP_ZERO_MEMORY) != 0u)
            memset(guest_ptr(address), 0, capacity);
        return address;
    }

    if (!g_merc_heap_oom_reported) {
        fprintf(stderr,
                "[RECOMP HEAP] allocation failed for %u bytes "
                "(heap=%08X, initial heap=%08X, %u blocks in %u regions)\n",
                requested, heap, g_merc_heap_handle,
                g_merc_heap_live, g_merc_heap_region_count);
        g_merc_heap_oom_reported = 1u;
    }
    return 0u;
}

static uint32_t merc_heap_allocate(
    uint32_t heap, uint32_t flags, uint32_t requested)
{
    uint32_t result;

    AcquireSRWLockExclusive(&g_merc_heap_lock);
    result = merc_heap_allocate_locked(heap, flags, requested);
    ReleaseSRWLockExclusive(&g_merc_heap_lock);
    return result;
}

static uint32_t merc_heap_free_locked(uint32_t address)
{
    const int32_t found = merc_heap_find(address);
    merc_heap_region *region;
    uint32_t index, size, i;

    if (address == 0u)
        return 1u;
    if (found < 0)
        return 0u;

    region = g_merc_heap_regions[found];
    size = merc_heap_capacity_at((uint32_t)found, address) / 16u;
    --g_merc_heap_live;
    g_merc_heap_live_bytes -= size * 16u;
    --region->live;
    if (region->tags == NULL) {
        merc_heap_drop_region((uint32_t)found);
        return 1u;
    }

    index = (address - region->start) / 16u;
    region->tags[index].size = 0u;
    if (index + size < region->count &&
        (region->tags[index + size].size & MERC_HEAP_USED) == 0u) {
        const uint32_t next = index + size;

        size += region->tags[next].size;
        merc_heap_unlist(region, next);
        region->tags[next].size = 0u;
    }
    if (index != 0u) {
        const uint32_t previous = index - region->tags[index - 1u].foot;

        if ((region->tags[previous].size & MERC_HEAP_USED) == 0u) {
            size += region->tags[previous].size;
            merc_heap_unlist(region, previous);
            index = previous;
        }
    }
    merc_heap_list(region, index, size);

    /* An empty chunk goes back to the lower bank, all but one: a script
     * allocating and freeing at a chunk's edge would give it back each time. */
    if (region->live == 0u && region->start != MERC_HEAP_ARENA_START) {
        for (i = 1u; i < g_merc_heap_region_count; ++i) {
            if (i != (uint32_t)found && g_merc_heap_regions[i]->live == 0u) {
                merc_heap_drop_region((uint32_t)found);
                break;
            }
        }
    }
    return 1u;
}

static uint32_t merc_heap_free(uint32_t address)
{
    uint32_t result;

    AcquireSRWLockExclusive(&g_merc_heap_lock);
    result = merc_heap_free_locked(address);
    ReleaseSRWLockExclusive(&g_merc_heap_lock);
    return result;
}

static uint32_t merc_heap_reallocate_locked(
    uint32_t heap, uint32_t flags, uint32_t address, uint32_t requested)
{
    const uint32_t capacity = merc_heap_aligned_size(requested);
    merc_heap_region *region;
    uint32_t result = 0u, have, old_requested;
    int32_t found;

    merc_heap_initialize(heap);
    if (address == 0u)
        return merc_heap_allocate_locked(heap, flags, requested);

    found = merc_heap_find(address);
    if (found < 0 || capacity == 0u)
        return 0u;

    region = g_merc_heap_regions[found];
    have = merc_heap_capacity_at((uint32_t)found, address);
    old_requested = region->requested;
    if (region->tags != NULL) {
        const uint32_t index = (address - region->start) / 16u;
        const uint32_t next = index + have / 16u;

        old_requested = region->tags[index].next;
        if (capacity > have && next < region->count &&
            (region->tags[next].size & MERC_HEAP_USED) == 0u &&
            have + region->tags[next].size * 16u >= capacity) {
            const uint32_t both = have / 16u + region->tags[next].size;

            merc_heap_unlist(region, next);
            region->tags[next].size = 0u;
            merc_heap_use(region, index, both, capacity / 16u, requested);
            g_merc_heap_live_bytes += capacity - have;
            have = capacity;
        }
        if (capacity <= have) {
            region->tags[index].next = requested;
            result = address;
        }
    } else if (capacity <= have) {
        region->requested = requested;
        result = address;
    }
    if (result != 0u) {
        if ((flags & MERC_HEAP_ZERO_MEMORY) != 0u && requested > old_requested)
            memset(guest_ptr(address + old_requested), 0, requested - old_requested);
        return result;
    }

    if ((flags & MERC_HEAP_REALLOC_IN_PLACE_ONLY) == 0u) {
        result = merc_heap_allocate_locked(heap, flags, requested);
        if (result != 0u) {
            memcpy(guest_ptr(result), guest_ptr(address),
                   old_requested < requested ? old_requested : requested);
            (void)merc_heap_free_locked(address);
        }
    }
    return result;
}

static uint32_t merc_heap_reallocate(
    uint32_t heap, uint32_t flags, uint32_t address, uint32_t requested)
{
    uint32_t result;

    AcquireSRWLockExclusive(&g_merc_heap_lock);
    result = merc_heap_reallocate_locked(heap, flags, address, requested);
    ReleaseSRWLockExclusive(&g_merc_heap_lock);
    return result;
}

static uint32_t merc_heap_size(uint32_t address, uint32_t *size)
{
    int32_t found;
    uint32_t result = 0u;

    AcquireSRWLockShared(&g_merc_heap_lock);
    found = merc_heap_find(address);
    if (found >= 0) {
        *size = merc_heap_capacity_at((uint32_t)found, address);
        result = 1u;
    }
    ReleaseSRWLockShared(&g_merc_heap_lock);
    return result;
}
#endif
