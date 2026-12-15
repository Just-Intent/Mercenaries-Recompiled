/* The game's main heap (retail 0x1806A0) is one fixed 18.6 MiB block with
 * 7,000 block descriptors at 0x406298. Large mods fill it while streaming;
 * the retail allocator then retries forever (0x1F70F0) instead of failing.
 *
 * With the extended graphics bank the retail 22.5 MiB graphics pool no longer
 * comes from the lower 64 MiB, so expanded_game_heap=1 gives 16 MiB of that
 * room to the main heap and moves its descriptors to a larger table. Without
 * the graphics bank the option is ignored: retail sizes leave no room.
 */
#include "kernel/xbox_memory_layout.h"
#include "mod_compatibility.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

void recomp_foundry_note(const char *category, const char *format, ...);

#define RETAIL_HEAP_ALLOCATION 0x0129999Au
#define RETAIL_HEAP_SIZE 0x0129599Au
#define RETAIL_HEAP_TABLE 0x00406298u
#define RETAIL_HEAP_BLOCKS 0x1B58u
/* foundry 0.558: the extra is the mod's game_heap_extra_mb (default 16,
 * 4 to 40), held to what the lower bank has free when the heap is made, less
 * LOWER_BANK_RESERVE for what the game allocates after it (sound, streaming
 * and render buffers); the block descriptors grow with it (1,024 per MiB
 * over 16). */
/* 0.560: 6 MiB wasn't enough: with game_heap_extra_mb=32 the 0.559 playtest
 * crashed on the opening screen (16 boots). */
#define LOWER_BANK_RESERVE (12u * 1024u * 1024u)
static uint32_t g_heap_extra, g_heap_blocks = 16384u;
#define EXPANDED_HEAP_EXTRA heap_extra()
#define EXPANDED_HEAP_BLOCKS g_heap_blocks
static uint32_t heap_extra(void);

static int expanded_heap(void)
{
    static int decided, expanded;
    if (!decided) {
        decided = 1;
        if (recomp_mod_expanded_game_heap()) {
            if (xbox_GetExtendedGraphicsPool())
                expanded = 1;
            else
                recomp_foundry_note("foundry-limits", "[GAME-HEAP] expanded_game_heap needs "
                                "extended_graphics_memory=1; using the retail size\n");
        }
    }
    return expanded;
}

static uint32_t heap_extra(void)
{
    static int decided;
    if (!decided) {
        decided = 1;
        int mb = recomp_mod_game_heap_extra_mb();
        uint32_t want, room, frontier = xbox_HeapFrontierBytes();
        if (mb < 4) mb = 4;
        if (mb > 40) mb = 40;
        want = (uint32_t)mb * 1024u * 1024u;
        room = frontier > RETAIL_HEAP_ALLOCATION + LOWER_BANK_RESERVE ?
               (frontier - RETAIL_HEAP_ALLOCATION - LOWER_BANK_RESERVE) & ~0xFFFFFu : 0u;
        /* never less than the 16 MiB every release gave (when asked for
         * that much and it fits at all), never past the room */
        if (room < 16u * 1024u * 1024u && frontier >= RETAIL_HEAP_ALLOCATION + 16u * 1024u * 1024u)
            room = 16u * 1024u * 1024u;
        g_heap_extra = want < room ? want : room;
        g_heap_blocks = 16384u + (g_heap_extra > 16u * 1024u * 1024u ?
                                  (g_heap_extra - 16u * 1024u * 1024u) / 1024u : 0u);
        recomp_foundry_note("foundry-limits", "[GAME-HEAP] heap: %u MB (retail %u KB; game_heap_extra_mb=%d asked, %u MB given; "
                        "%u KB free in the lower bank before it, %u KB kept for after; %u block descriptors)\n",
                (RETAIL_HEAP_SIZE + g_heap_extra) / (1024u * 1024u), RETAIL_HEAP_SIZE / 1024u, mb,
                g_heap_extra / (1024u * 1024u), frontier / 1024u, LOWER_BANK_RESERVE / 1024u, g_heap_blocks);
        fflush(stderr);
    }
    return g_heap_extra;
}

uint32_t recomp_game_heap_allocation(void)
{
    uint32_t size = RETAIL_HEAP_ALLOCATION;
    if (expanded_heap()) {
        size += EXPANDED_HEAP_EXTRA;
        recomp_foundry_note("foundry-limits", "[GAME-HEAP] main heap %u bytes (retail %u), "
                        "%u bytes free in the lower bank before it\n",
                size, RETAIL_HEAP_ALLOCATION, xbox_HeapFrontierBytes());
        fflush(stderr);
    }
    return size;
}

uint32_t recomp_game_heap_size(void)
{
    return RETAIL_HEAP_SIZE + (expanded_heap() ? EXPANDED_HEAP_EXTRA : 0u);
}

uint32_t recomp_game_heap_blocks(void)
{
    if (!expanded_heap())
        return RETAIL_HEAP_BLOCKS;
    (void)heap_extra();
    return EXPANDED_HEAP_BLOCKS;
}

uint32_t recomp_game_heap_table(void)
{
    static uint32_t table;
    if (!expanded_heap())
        return RETAIL_HEAP_TABLE;
    if (!table) {
        table = xbox_HeapAlloc(EXPANDED_HEAP_BLOCKS * 8u, 64u);
        if (!table) {
            recomp_foundry_note("foundry-limits", "[GAME-HEAP] cannot allocate %u block descriptors\n",
                    EXPANDED_HEAP_BLOCKS);
            fflush(stderr);
            exit(86);
        }
    }
    return table;
}

/* Called with the main heap's allocation; zero means the lower bank was full. */
void recomp_game_heap_check(uint32_t base)
{
    if (base) {
        /* foundry 0.560: the lower bank once the main heap is made */
        recomp_foundry_note("foundry-limits", "[GAME-HEAP] main heap at %08X, %u KB\n", base,
                            (RETAIL_HEAP_ALLOCATION + (expanded_heap() ? EXPANDED_HEAP_EXTRA : 0u)) / 1024u);
        xbox_HeapReport("main heap made");
        return;
    }
    recomp_foundry_note("foundry-limits", "[GAME-HEAP] cannot allocate the %u-byte main heap%s\n",
            RETAIL_HEAP_ALLOCATION + (expanded_heap() ? EXPANDED_HEAP_EXTRA : 0u),
            expanded_heap() ? "; set expanded_game_heap=0" : "");
    fflush(stderr);
    exit(86);
}
