/* Ground drawn over a cover (foundry 0.505; mercfoundry/ground_cover.py builds the data).
 *
 * A map dug into a pit under a tunnel network keeps the pit for physics, and
 * a model lid over it never looked like the ground round it (the game draws
 * its ground in its own passes: up to four layer textures a pass with each
 * one's paint as vertex alpha, the baked COLR colours, modulate 2x, the
 * terrain's fog). So the ground itself is drawn at the cover's heights:
 * DATAxbox\foundry\cover.bin lists grid vertices (column, row, metres) per
 * map, keyed by the road meshes' fingerprint (size, spacing, eight physics
 * heights). Each call the terrain's patch builders make to the height lookup
 * 0x146A10 (column, row: arguments at esp, esp + 4 after the call; the
 * height in metres on the x87 stack) is followed by recomp_drawn_height,
 * which puts a listed vertex's cover height there instead: the layer,
 * single-pass and decal vertices (0x21BCF0, 0x21BE90, 0x21C2E0, 0x21CDD0)
 * and the terrain's other vertex writers (0x21D080, 0x21D510, 0x21E390,
 * 0x21E9D0); Patch-Generated.py's patch_terrain_drawn_heights. Physics, AI
 * and placement call 0x146A10 from elsewhere (0x146730, 0x146F30) and still
 * get the pit. Road meshes (road_meshes.h, roads_grid) sit on the drawn heights too.
 *
 * developer.ini [Developer] ground_cover=0 turns it off. */
#ifndef MERC_GROUND_COVER_H
#define MERC_GROUND_COVER_H

/* Included after road_meshes.h: its height read (roads_height), file
 * helpers and size/spacing addresses. */
#define COVER_PATCHES 0x0064314Cu      /* the patch records: reallocated when a map loads */

static uint8_t *g_cover_file;
static size_t g_cover_file_size;
static int g_cover_tried, g_cover_on = -1;
static uint32_t g_cover_map;
/* 0.530: the map a cover was chosen for: size and spacing too, not only the
 * patch records (Gaza's gaza_tunnels: the records moved only after the new
 * map's patches were built, so its cover matched once they'd been drawn
 * without it), and while none matched it's looked for again every 4,096
 * look-ups (the heights may still be loading at the first). */
static int g_cover_for_size, g_cover_retry, g_cover_tries;
static float g_cover_for_spacing;
static float *g_cover_h;               /* size x size, NaN where the ground is drawn as it is */
static int g_cover_size;
static unsigned g_cover_count, g_cover_said;

static void cover_load_file(void)
{
    WCHAR path[MAX_PATH];
    g_cover_tried = 1;
    if (!xbox_translate_path("D:\\DATAxbox\\foundry\\cover.bin", path, MAX_PATH))
        return;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;                         /* no covers: nothing said, most mods have none */
    LARGE_INTEGER size;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 16 && size.QuadPart < 0x4000000) {
        g_cover_file = (uint8_t *)malloc((size_t)size.QuadPart);
        DWORD got = 0;
        if (g_cover_file && ReadFile(f, g_cover_file, (DWORD)size.QuadPart, &got, NULL) && got == size.QuadPart)
            g_cover_file_size = got;
        else {
            free(g_cover_file);
            g_cover_file = NULL;
        }
    }
    CloseHandle(f);
    xbox_preview_log_event("cover", "cover.bin: %u bytes", (unsigned)g_cover_file_size);
}

/* This map's cover, when the map changes (size, spacing or patch records). quiet: a retry, logged only on a match. */
static void cover_choose(uint32_t patches, int quiet)
{
    char seen[160] = "";
    int seen_len = 0;
    g_cover_map = patches;
    g_cover_for_size = (int16_t)roads_g16(ROADS_SIZE);
    g_cover_for_spacing = roads_gf(ROADS_SPACING);
    free(g_cover_h);
    g_cover_h = NULL;
    g_cover_size = 0;
    g_cover_count = 0;
    g_cover_said = 0;
    if (!g_cover_tried)
        cover_load_file();
    if (!g_cover_file)
        return;
    int size = (int16_t)roads_g16(ROADS_SIZE);
    float spacing = roads_gf(ROADS_SPACING);
    size_t at = 0;
    while (at + 84 <= g_cover_file_size && !memcmp(g_cover_file + at, "FGC1", 4)) {
        const uint8_t *s = g_cover_file + at;
        uint32_t bytes = roads_u32(s + 4);
        if (bytes < 84 || at + bytes > g_cover_file_size)
            break;
        int match = roads_u16(s + 8) == size && fabsf(roads_f32(s + 12) - spacing) < 1e-4f;
        int why = match ? -1 : -2;
        for (unsigned i = 0; match && i < 8; i++) {
            const uint8_t *p = s + 16 + 8 * i;
            match = fabsf(roads_height(roads_u16(p), roads_u16(p + 2)) - roads_f32(p + 4)) < 0.01f;
            if (!match)
                why = (int)i;
        }
        if (!match && seen_len < (int)sizeof(seen) - 80) {
            /* what it was keyed to and what the map had */
            if (why == -2)
                seen_len += snprintf(seen + seen_len, sizeof(seen) - seen_len, "; a cover for %ux%u at %.1f m",
                                     roads_u16(s + 8), roads_u16(s + 8), roads_f32(s + 12));
            else {
                const uint8_t *p = s + 16 + 8 * why;
                seen_len += snprintf(seen + seen_len, sizeof(seen) - seen_len,
                                     "; a cover for %ux%u: height at %u,%u %.2f m, the map's %.2f m",
                                     roads_u16(s + 8), roads_u16(s + 8), roads_u16(p), roads_u16(p + 2),
                                     roads_f32(p + 4), roads_height(roads_u16(p), roads_u16(p + 2)));
            }
        }
        if (match && size > 0 && size <= 1024) {
            unsigned count = roads_u32(s + 80), i, lifted = 0;
            g_cover_h = (float *)malloc((size_t)size * size * sizeof(float));
            if (!g_cover_h)
                return;
            for (i = 0; i < (unsigned)(size * size); i++)
                g_cover_h[i] = NAN;
            for (i = 0; i < count && 84u + 8u * (i + 1) <= bytes; i++) {
                const uint8_t *v = s + 84 + 8 * i;
                unsigned c = roads_u16(v), r = roads_u16(v + 2);
                if (c < (unsigned)size && r < (unsigned)size) {
                    float h = roads_f32(v + 4);
                    if (h > roads_height((int)c, (int)r) + 0.01f)
                        lifted++;
                    g_cover_h[r * (unsigned)size + c] = h;
                    g_cover_count++;
                }
            }
            g_cover_size = size;
            xbox_preview_log_event("cover", "map %dx%d matched%s: the ground drawn at a cover's heights at %u "
                                   "vertices (%u above the ground's own), physics kept", size, size,
                                   quiet ? " (looked for again)" : "", g_cover_count, lifted);
            return;
        }
        at += bytes;
    }
    if (!quiet)
        xbox_preview_log_event("cover", "map %dx%d at %.1f m: no cover for it%s", size, size, spacing, seen);
}

/* The drawn height at a grid vertex: the cover's, or NaN (the ground's own). */
static float cover_drawn(int col, int row)
{
    if (g_cover_on < 0) {
        g_cover_on = recomp_dev_ini_int("ground_cover", 1) != 0;
        xbox_preview_log_event("cover", "terrain builder reached: ground cover %s", g_cover_on ? "on" : "off");
    }
    if (!g_cover_on || !g_xbox_mem_offset)
        return NAN;
    uint32_t patches = guest_u32(COVER_PATCHES);
    if (patches != g_cover_map || (int16_t)roads_g16(ROADS_SIZE) != g_cover_for_size ||
        roads_gf(ROADS_SPACING) != g_cover_for_spacing) {
        g_cover_retry = 0;
        g_cover_tries = 0;
        cover_choose(patches, 0);
    } else if (!g_cover_h && g_cover_file && g_cover_tries < 64 && ++g_cover_retry >= 4096) {
        /* none matched: the heights may not have been in yet; looked for again a while */
        g_cover_retry = 0;
        g_cover_tries++;
        cover_choose(patches, 1);
    }
    if (!g_cover_h || g_cover_size <= 0)
        return NAN;
    /* 0x146A10 wraps its column and row into the grid */
    col %= g_cover_size;
    row %= g_cover_size;
    if (col < 0) col += g_cover_size;
    if (row < 0) row += g_cover_size;
    return g_cover_h[row * g_cover_size + col];
}

/* After a terrain builder's call to 0x146A10 (esp: its arguments, column then row). */
void recomp_drawn_height(uint32_t esp_)
{
    int col = (int32_t)guest_u32(esp_), row = (int32_t)guest_u32(esp_ + 4u);
    float h = cover_drawn(col, row);
    if (h != h)
        return;
    if (g_cover_said < 6u) {
        g_cover_said++;
        xbox_preview_log_sample("cover", "vertex %d,%d drawn at %.2f m (the ground's own %.2f m)", col, row, h,
                                (double)g_fp_stack[g_fp_top & 7u]);
    }
    g_fp_stack[g_fp_top & 7u] = (double)h;
}
#endif
