/* Road meshes (foundry 0.412; mercfoundry/road_mesh.py builds the data).
 *
 * A mod's roads as triangles of their own instead of terrain decals: the
 * toolkit cuts each road ribbon and junction surface along the terrain's own
 * triangles and writes, per patch, triangle lists of (x, z, u, v, colour) to
 * DATAxbox\foundry\roads.bin, one section per map with a fingerprint of its
 * terrain (size, spacing, eight heights).
 *
 * The terrain pass draws each visible patch with 0x21E040; the hook at
 * 0x21E294 (Patch-Generated: right after the patch's decals, with the decal
 * states still set: z-write off, alpha blend, stage 0 modulate-2x, the
 * terrain vertex shader and its constants) calls recomp_roads_draw with the
 * patch's cache slot. Each vertex is put in the terrain's own 16-byte format
 * (0x21CDD0: u16 x, y, z = floor((coord + offset) * scale) + 0x8000, the
 * colour, s16 u and -v), its height on the plane of the terrain triangle it
 * lies in, from the live heights (craters too), rounded up so it sits on or
 * just above the ground, and drawn with D3DDevice_DrawVerticesUP (0x28A990)
 * from the scratch space below the game's stack. The patch's own stream
 * (0x2105A0) is set back afterwards, since an UP draw takes stream 0.
 *
 * A section's hide mask (0.413) names decal textures left undrawn on patches
 * with road meshes (recomp_roads_hide, hooked at 0x21E234): a "mesh" road is
 * laid as decals too, so road_meshes=0 gives the decal roads back.
 *
 * developer.ini [Developer] road_meshes=0 turns it off; road_lift=N raises
 * every vertex N more height steps (default 0); road_depth_bias (depth units,
 * default 16) and road_depth_slope (hundredths, default 200) set the meshes'
 * depth offset (0.420), both 0 for none. road_tint=1 (0.458) draws every
 * road-mesh triangle in a flat colour (roads magenta, junction surfaces and
 * pieces cyan; the textures' alpha kept), to tell a fault inside the drawn
 * meshes (a texture, its small mips) from ground they don't cover. */
#ifndef MERC_ROAD_MESHES_H
#define MERC_ROAD_MESHES_H

#define ROADS_HEIGHTS 0x0064326Cu
#define ROADS_BLOCKS 0x00643274u
#define ROADS_SIZE 0x00643310u        /* height samples per side (s16) */
#define ROADS_BLOCK 0x00643300u       /* samples per height block side (s16) */
#define ROADS_STEP 0x00643290u        /* metres per height unit */
#define ROADS_SPACING 0x00643284u     /* metres per cell */
#define ROADS_ORIGIN_X 0x0064327Cu
#define ROADS_ORIGIN_Z 0x00643278u
#define ROADS_SCALE_XZ 0x00643388u
#define ROADS_SCALE_Y 0x0064338Cu
#define ROADS_PATCHES 0x0064314Cu     /* the patch records: reallocated when a map loads */
#define ROADS_SIDE 0x0064330Cu        /* patches per side */
#define ROADS_CACHE 0x00643384u       /* the patch geometry cache (0x643370 + 0x14) */
#define ROADS_DTEX 0x006431A8u       /* the 16 decal textures */
#define ROADS_CHUNK 765u              /* vertices per UP draw (12 KB of scratch, whole triangles) */

BOOL xbox_translate_path(const char *xbox_path, WCHAR *host_path_buf, DWORD buf_size);
int recomp_dev_ini_int(const char *key, int fallback);

static uint8_t roads_g8(uint32_t a) { return *(const uint8_t *)guest_ptr(a); }
static uint16_t roads_g16(uint32_t a) { uint16_t v; memcpy(&v, guest_ptr(a), 2); return v; }
static float roads_gf(uint32_t a) { float v; memcpy(&v, guest_ptr(a), 4); return v; }

static uint8_t *g_roads_file;
static size_t g_roads_file_size;
static int g_roads_file_tried;
static int g_roads_on = -1, g_roads_lift, g_roads_tint;
static uint32_t g_roads_tint_colour;
static uint32_t g_roads_map;               /* the patch records the choice below was made for */
static const uint8_t *g_roads_section;     /* this map's section, or NULL */
static uint32_t *g_roads_index;            /* per patch: offset of its record in the section, 0 none */
static unsigned g_roads_side, g_roads_logged, g_roads_hide;
/* 0.417: the decal textures the meshes draw (DTEX bits), and the texture
 * handles this file holds a reference on in the game's texture manager */
static unsigned g_roads_used, g_roads_held_count;
static uint32_t g_roads_held[16];
/* 0.480: the DTEX handle each used slot had when held (0: none), so a reload
 * that keeps ROADS_PATCHES at the same address but gives the decal textures
 * new handles is seen (Gaza's junction sand came back after a reload) */
static uint32_t g_roads_pinned[16];
/* 0.417: the hidden strips' starts, put back after the decals */
static uint32_t g_roads_hid_slot;
static int16_t g_roads_hid_start[16];

static void roads_load_file(void)
{
    WCHAR path[MAX_PATH];
    g_roads_file_tried = 1;
    /* 0.415: the disc root holds DATAxbox (as the mod overlay keys it); 0.412
     * asked for D:\foundry\roads.bin, never there, and said nothing */
    if (!xbox_translate_path("D:\\DATAxbox\\foundry\\roads.bin", path, MAX_PATH)) {
        xbox_preview_log_event("roads", "roads.bin: the path didn't translate");
        return;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        xbox_preview_log_event("roads", "roads.bin: none at %ls (no road meshes)", path);
        return;
    }
    LARGE_INTEGER size;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 16 && size.QuadPart < 0x10000000) {
        g_roads_file = (uint8_t *)malloc((size_t)size.QuadPart);
        DWORD got = 0;
        if (g_roads_file && ReadFile(f, g_roads_file, (DWORD)size.QuadPart, &got, NULL) && got == size.QuadPart)
            g_roads_file_size = got;
        else {
            free(g_roads_file);
            g_roads_file = NULL;
        }
    }
    CloseHandle(f);
    xbox_preview_log_event("roads", "roads.bin: %u bytes", (unsigned)g_roads_file_size);
}

/* 0x146A10's height (metres) at a grid vertex */
static float roads_height(int col, int row)
{
    uint32_t heights = guest_u32(ROADS_HEIGHTS), blocks = guest_u32(ROADS_BLOCKS);
    int size = (int16_t)roads_g16(ROADS_SIZE), block = (int16_t)roads_g16(ROADS_BLOCK);
    if (!heights || !blocks || size <= 0 || block <= 0)
        return 0.f;
    if (col < 0) col = 0;
    if (row < 0) row = 0;
    if (col >= size) col = size - 1;
    if (row >= size) row = size - 1;
    int bpr = size / block, blk = (row / block) * bpr + col / block;
    uint8_t v = roads_g8(heights + (uint32_t)(blk * block * block + (row % block) * block + col % block));
    uint8_t shift = roads_g8(blocks + (uint32_t)blk * 4u);
    int16_t base = (int16_t)roads_g16(blocks + (uint32_t)blk * 4u + 2u);
    return (float)(((int)v << (shift & 31)) + base) * roads_gf(ROADS_STEP);
}

static uint32_t roads_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t roads_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static float roads_f32(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }

/* Picks this map's section (when the patch records change: a map loaded). */
static void roads_choose(uint32_t patches)
{
    g_roads_map = patches;
    g_roads_section = NULL;
    free(g_roads_index);
    g_roads_index = NULL;
    g_roads_used = 0;
    if (!g_roads_file_tried)
        roads_load_file();
    if (!g_roads_file)
        return;
    int size = (int16_t)roads_g16(ROADS_SIZE);
    float spacing = roads_gf(ROADS_SPACING);
    unsigned side = guest_u32(ROADS_SIDE);
    size_t at = 0;
    while (at + 16 <= g_roads_file_size && !memcmp(g_roads_file + at, "FRD1", 4)) {
        const uint8_t *s = g_roads_file + at;
        uint32_t bytes = roads_u32(s + 4);
        if (bytes < 84 || at + bytes > g_roads_file_size)
            break;
        int match = roads_u16(s + 8) == size && fabsf(roads_f32(s + 12) - spacing) < 1e-4f;
        for (unsigned i = 0; match && i < 8; i++) {
            const uint8_t *p = s + 16 + 8 * i;
            match = fabsf(roads_height(roads_u16(p), roads_u16(p + 2)) - roads_f32(p + 4)) < 0.01f;
        }
        if (match && side && side <= 1024) {
            unsigned count = roads_u16(s + 80), i;
            size_t off = 84;
            g_roads_index = (uint32_t *)calloc((size_t)side * side, 4);
            for (i = 0; g_roads_index && i < count && off + 8 <= bytes; i++) {
                unsigned px = roads_u16(s + off), pz = roads_u16(s + off + 2), n = roads_u16(s + off + 4), b;
                if (px < side && pz < side)
                    g_roads_index[pz * side + px] = (uint32_t)off;
                off += 8;
                for (b = 0; b < n && off + 8 <= bytes; b++) {
                    if (s[off] < 16u)
                        g_roads_used |= 1u << s[off];
                    off += 8 + (size_t)roads_u32(s + off + 4) * 16u;
                }
            }
            g_roads_section = s;
            g_roads_side = side;
            g_roads_hide = roads_u16(s + 10);
            xbox_preview_log_event("roads", "map %dx%d matched: %u patches with road meshes (%u bytes); decal "
                                   "textures hidden under them: %04X", size, size, count, bytes, g_roads_hide);
            return;
        }
        at += bytes;
    }
    xbox_preview_log_event("roads", "map %dx%d: no road meshes for it", size, size);
}

typedef struct { double x, z; int64_t qx, qz, qy; } roads_grid_vertex;

static float cover_drawn(int col, int row);   /* ground_cover.h: a cover's height, or NaN */

static void roads_grid(int c, int r, roads_grid_vertex *g)
{
    float drawn = cover_drawn(c, r);      /* foundry 0.505: on the ground as drawn */
    double cell = roads_gf(ROADS_SPACING), sxz = roads_gf(ROADS_SCALE_XZ), sy = roads_gf(ROADS_SCALE_Y);
    g->x = c * cell - roads_gf(ROADS_ORIGIN_X);
    g->z = r * cell - roads_gf(ROADS_ORIGIN_Z);
    g->qx = (int64_t)floor((g->x + 8192.0) * sxz);
    g->qz = (int64_t)floor((g->z + 8192.0) * sxz);
    g->qy = (int64_t)floor(((double)(drawn == drawn ? drawn : roads_height(c, r)) + 1024.0) * sy);
}

/* One road vertex in the terrain's format. */
static void roads_vertex(const uint8_t *in, int px, int pz, uint8_t *out)
{
    double cell = roads_gf(ROADS_SPACING), sxz = roads_gf(ROADS_SCALE_XZ);
    double x = roads_f32(in), z = roads_f32(in + 4);
    double gx = (x + roads_gf(ROADS_ORIGIN_X)) / cell, gz = (z + roads_gf(ROADS_ORIGIN_Z)) / cell;
    int c = (int)floor(gx), r = (int)floor(gz);
    if (c < px * 8) c = px * 8;
    if (c > px * 8 + 7) c = px * 8 + 7;
    if (r < pz * 8) r = pz * 8;
    if (r > pz * 8 + 7) r = pz * 8 + 7;
    double fx = gx - c, fz = gz - r;
    roads_grid_vertex a, b, d;
    if (fx + fz <= 1.0) {        /* (c, r) (c+1, r) (c, r+1) */
        roads_grid(c, r, &a); roads_grid(c + 1, r, &b); roads_grid(c, r + 1, &d);
    } else {                     /* (c+1, r) (c+1, r+1) (c, r+1) */
        roads_grid(c + 1, r, &a); roads_grid(c + 1, r + 1, &b); roads_grid(c, r + 1, &d);
    }
    int64_t qx = (int64_t)floor((x + 8192.0) * sxz), qz = (int64_t)floor((z + 8192.0) * sxz);
    /* the plane through the three quantized corners, at (qx, qz) */
    double ax = (double)(b.qx - a.qx), az = (double)(b.qz - a.qz), ay = (double)(b.qy - a.qy);
    double bx = (double)(d.qx - a.qx), bz = (double)(d.qz - a.qz), by = (double)(d.qy - a.qy);
    double den = ax * bz - az * bx, y = (double)a.qy;
    if (fabs(den) > 1e-9) {
        double ex = (double)(qx - a.qx), ez = (double)(qz - a.qz);
        double s = (ex * bz - ez * bx) / den, t = (ax * ez - az * ex) / den;
        y += s * ay + t * by;
    }
    int64_t qy = (int64_t)ceil(y - 1e-6) + g_roads_lift;
    uint16_t w[3] = {(uint16_t)(qx + 0x8000), (uint16_t)(qy + 0x8000), (uint16_t)(qz + 0x8000)};
    int16_t u = (int16_t)roads_u16(in + 8), v = (int16_t)roads_u16(in + 10);
    memcpy(out, w, 6);
    memset(out + 6, 0, 2);
    if (g_roads_tint)
        memcpy(out + 8, &g_roads_tint_colour, 4);
    else
        memcpy(out + 8, in + 12, 4);             /* colour */
    int16_t uv[2] = {u, (int16_t)-v};
    memcpy(out + 12, uv, 4);
}

static void roads_guest_call(uint32_t stack, uint32_t va, unsigned count, const uint32_t *args)
{
    recomp_func_t fn = recomp_lookup(va);
    if (!fn)
        return;
    g_esp = stack;
    for (unsigned i = count; i > 0; --i)
        recomp_guest_push_u32(args[i - 1]);
    recomp_guest_push_u32(0u);
    fn();
}

/* 0.420: the road meshes lie in the terrain triangles' own planes, so they
 * fought them for depth (Gaza: "tons of the roads are flashing", worst far
 * off). Around the meshes' draws the pass puts the emulator's private road
 * offset method (0x1FF0, src/nv2a/nv2a_pgraph_d3d11.c: bias in depth units,
 * slope factor in hundredths, toward the camera) in the game's pushbuffer, so
 * it lands in order with them; the game's own polygon offset state is
 * untouched. The pushbuffer is the XDK device's (0x299378: put at +0, the
 * threshold at +4); 0x28EBA0 (dwords) makes room, as DrawVerticesUP does. */
static uint32_t g_roads_offset;

static void roads_push_offset(uint32_t stack, uint32_t value)
{
    uint32_t words = 2u, dev = guest_u32(0x00299378u);
    if (dev < 0x10000u)
        return;
    roads_guest_call(stack, 0x0028EBA0u, 1, &words);
    uint32_t put = guest_u32(dev);
    if (put < 0x10000u)
        return;
    uint32_t cmd[2] = {(1u << 18) | 0x1FF0u, value}, next = put + 8u;
    memcpy(guest_ptr(put), cmd, 8);
    memcpy(guest_ptr(dev), &next, 4);
}

/* 0.417: the game's texture manager (0x7934C8) loads a texture while it has
 * references: 0x1F7A70 (handle, 1) adds one (loading it), 0x1F7AF0 (handle,
 * 1) drops one. A patch's cache slot holds one on each decal texture its
 * decals use (0x1F1890 at build, 0x1F1970 at eviction), so a texture only the
 * road meshes use (the junction surfaces') was never loaded and drew whatever
 * the manager had in its place (Gaza: sand). One reference each, from a map's
 * match to the next map. */
static void roads_manager(uint32_t va, uint32_t handle)
{
    recomp_saved_guest_cpu_context saved;
    recomp_func_t fn = recomp_lookup(va);
    if (!fn || !handle)
        return;
    recomp_save_guest_cpu_context(&saved);
    g_esp = (saved.esp - 0x4000u) & ~15u;
    recomp_guest_push_u32(1u);
    recomp_guest_push_u32(handle);
    recomp_guest_push_u32(0u);
    g_ecx = 0x007934C8u;
    fn();
    recomp_restore_guest_cpu_context(&saved);
}

static void roads_release(void)
{
    for (unsigned i = 0; i < g_roads_held_count; i++)
        roads_manager(0x001F7AF0u, g_roads_held[i]);
    g_roads_held_count = 0;
}

static void roads_hold(void)
{
    for (unsigned t = 0; t < 16u; t++) {
        g_roads_pinned[t] = 0;
        if (g_roads_used & (1u << t)) {
            uint32_t handle = guest_u32(ROADS_DTEX + 4u * t);
            g_roads_pinned[t] = handle;
            if (handle) {
                roads_manager(0x001F7A70u, handle);
                g_roads_held[g_roads_held_count++] = handle;
                xbox_preview_log_sample("roads", "pinned decal texture slot %u (handle %08X)", t, handle);
            }
        }
    }
    if (g_roads_held_count)
        xbox_preview_log_event("roads", "holding %u decal textures for the road meshes (DTEX bits %04X)",
                               g_roads_held_count, g_roads_used);
}

/* 0.480: the used slots' handles differ from the pinned ones */
static int roads_handles_moved(void)
{
    for (unsigned t = 0; t < 16u; t++)
        if ((g_roads_used & (1u << t)) && guest_u32(ROADS_DTEX + 4u * t) != g_roads_pinned[t])
            return 1;
    return 0;
}

/* 0.486: a game state change (0x185370 / 0x188410 call 0x179680, which runs
 * 0x1F7580 on the texture manager) frees every loaded texture's data
 * (entry + 0x10 to 0, state + 0x20 to 4) but keeps the references (u16s at
 * entry + 0x18) and the handles. Only a reference count change re-queues an
 * entry to load (0x1F77F0), so the decal textures the patch cache adds to and
 * drops from came back and the one only the road meshes hold (Gaza's
 * gaza_road_junction) stayed freed: sand. Each held handle's entry is looked at
 * every 3 s and when the world is drawn again after a gap; a freed one is
 * dropped and added again (loading it). The manager's handle table: open
 * addressing, slot handle & (size - 1), keys at + 0x54, entries at + 0x50,
 * size at + 0x48 (0x1F2A20). */
#define ROADS_TEXMGR 0x007934C8u
static uint64_t g_roads_checked_ms, g_roads_drawn_ms;
static unsigned g_roads_state_lines, g_roads_repins;

static uint32_t roads_tex_entry(uint32_t handle)
{
    uint32_t size = guest_u32(ROADS_TEXMGR + 0x48u), keys = guest_u32(ROADS_TEXMGR + 0x54u),
             ents = guest_u32(ROADS_TEXMGR + 0x50u), mask = size - 1u;
    if (!handle || !size || size > 0x10000u || (size & mask) || keys < 0x10000u ||
        keys > 0x04000000u - 4u * size || ents < 0x10000u || ents > 0x04000000u - 4u * size)
        return 0;
    for (uint32_t n = 0, i = handle & mask; n < size; n++, i = (i + 1u) & mask) {
        uint32_t k = guest_u32(keys + 4u * i);
        if (!k)
            return 0;
        if (k == handle) {
            uint32_t e = guest_u32(ents + 4u * i);
            return e >= 0x10000u && e <= 0x03FFFF00u ? e : 0;
        }
    }
    return 0;
}

/* 0.491: what says a texture is loaded. The manager's entries are texture
 * objects (vtable 0x301FF0, built by 0x215D10): + 0x10 is only the file's
 * buffer, freed once the texture is built (0x1F7290), so it's 0 for loaded
 * ones too (0.488's scan read 0 loaded); the texture itself is at + 0x44
 * (its pixels at + 0x48), which the release (vtable + 0x30, 0x216150: what
 * a state change's flush and an unload call) zeroes. */
#define ROADS_TEX_VTABLE 0x00301FF0u
static int roads_tex_loaded(uint32_t e)
{
    return e && guest_u32(e) == ROADS_TEX_VTABLE && guest_u32(e + 0x44u) != 0;
}

static void roads_check_held(int again)
{
    for (unsigned t = 0; t < 16u; t++) {
        uint32_t h = g_roads_pinned[t];
        if (!(g_roads_used & (1u << t)) || !h)
            continue;
        uint32_t e = roads_tex_entry(h);
        const uint32_t tex = e ? guest_u32(e + 0x44u) : 0, pixels = e ? guest_u32(e + 0x48u) : 0;
        const int loaded = roads_tex_loaded(e);
        unsigned state = e ? roads_g8(e + 0x20u) : 0xFFu, res = e ? roads_g8(e + 0x22u) : 0xFFu,
                 refs = e ? roads_g16(e + 0x1Au) : 0;
        if (again && g_roads_state_lines < 400u) {
            g_roads_state_lines++;
            xbox_preview_log_sample("roads", "world drawn again: decal texture slot %u handle %08X entry %08X "
                                   "texture %08X pixels %08X state %u list %u level-1 refs %u (%s)", t, h, e, tex,
                                   pixels, state, res, refs, !e ? "not in the manager" : loaded ? "loaded" : "freed");
        }
        /* 0.491: held again whenever it isn't loaded, whatever its state
         * (0.486-0.490 only at state 4, and read "loaded" from the wrong
         * field), or added back when it has left the manager */
        if (!loaded) {
            g_roads_repins++;
            if (g_roads_repins <= 200u)
                xbox_preview_log_sample("roads", "decal texture slot %u (handle %08X) %s (state %u, list %u, %u refs): "
                                       "holding it again (re-pin %u)", t, h, e ? "not loaded" : "not in the manager",
                                       state, res, refs, g_roads_repins);
            if (e)
                roads_manager(0x001F7AF0u, h);
            roads_manager(0x001F7A70u, h);
            static unsigned after;
            const uint32_t e2 = roads_tex_entry(h);
            if (after < 60u) {
                after++;
                xbox_preview_log_sample("roads", "decal texture slot %u (handle %08X) after the re-pin: %s", t, h,
                                       roads_tex_loaded(e2) ? "loaded" : e2 ? "still not loaded (drawn as it loads?)"
                                                                            : "still not in the manager");
            }
        }
    }
}

/* 0.487: after a state change frees the loaded textures (0x179680; Gaza:
 * the HQ leader drawn with a black face), the whole manager table is looked
 * at 5 s and 20 s on: how many entries, how many loaded, and the handles of
 * those still referenced (a u16 at + 0x18 .. + 0x1E) but freed (data 0,
 * state 4), which draw with whatever texture is bound. Log only: reloading
 * them all could undo the memory the flush frees on purpose. */
uint64_t g_recomp_tex_flush_ms;
static unsigned g_recomp_tex_scans;
void recomp_tex_flush_note(void)
{
    g_recomp_tex_flush_ms = GetTickCount64();
    g_recomp_tex_scans = 0;
    xbox_preview_log_sample("textures", "a state change frees every loaded texture's data (0x179680); "
                            "references kept, looked at in 5 s and 20 s");
}
static void roads_tex_scan(unsigned at_s)
{
    const uint32_t size = guest_u32(ROADS_TEXMGR + 0x48u), keys = guest_u32(ROADS_TEXMGR + 0x54u),
                   ents = guest_u32(ROADS_TEXMGR + 0x50u);
    if (!size || size > 0x10000u || (size & (size - 1u)) || keys < 0x10000u || keys > 0x04000000u - 4u * size ||
        ents < 0x10000u || ents > 0x04000000u - 4u * size)
        return;
    unsigned n = 0, loaded = 0, freed = 0, listed = 0;
    char list[400] = "";
    size_t used = 0;
    for (uint32_t i = 0; i < size; i++) {
        const uint32_t k = guest_u32(keys + 4u * i);
        if (!k)
            continue;
        const uint32_t e = guest_u32(ents + 4u * i);
        if (e < 0x10000u || e > 0x03FFFF00u)
            continue;
        n++;
        const unsigned refs = (unsigned)roads_g16(e + 0x18u) + roads_g16(e + 0x1Au) + roads_g16(e + 0x1Cu) +
                              roads_g16(e + 0x1Eu);
        if (guest_u32(e) != ROADS_TEX_VTABLE)
            continue;
        if (roads_tex_loaded(e))
            loaded++;
        else if (refs) {
            freed++;
            if (listed < 32u && used < sizeof(list) - 12u) {
                listed++;
                used += (size_t)snprintf(list + used, sizeof(list) - used, " %08X", k);
            }
        }
    }
    xbox_preview_log_sample("textures", "%u s after the state change: %u textures, %u loaded, %u referenced but "
                            "freed%s%s", at_s, n, loaded, freed, freed ? ":" : "", list);
}
void recomp_tex_flush_check(void)
{
    if (!g_recomp_tex_flush_ms || g_recomp_tex_scans >= 2u)
        return;
    const uint64_t since = GetTickCount64() - g_recomp_tex_flush_ms;
    if ((g_recomp_tex_scans == 0u && since >= 5000u) || (g_recomp_tex_scans == 1u && since >= 20000u)) {
        roads_tex_scan(g_recomp_tex_scans ? 20u : 5u);
        g_recomp_tex_scans++;
    }
}

/* The section's record offset for a cache slot's patch (0: none, or off). */
static uint32_t roads_patch(uint32_t slot, unsigned *px_out, unsigned *pz_out)
{
    if (g_roads_on < 0) {
        g_roads_on = recomp_dev_ini_int("road_meshes", 1) != 0;
        g_roads_lift = recomp_dev_ini_int("road_lift", 0);
        if (g_roads_lift < 0 || g_roads_lift > 64) g_roads_lift = 0;
        g_roads_tint = recomp_dev_ini_int("road_tint", 0);
        if (g_roads_tint < 0 || g_roads_tint > 2) g_roads_tint = 1;
        int bias = recomp_dev_ini_int("road_depth_bias", 16), slope = recomp_dev_ini_int("road_depth_slope", 200);
        if (bias < 0 || bias > 0xFFFF) bias = 16;
        if (slope < 0 || slope > 0xFFFF) slope = 200;
        g_roads_offset = (uint32_t)bias | (uint32_t)slope << 16;
        xbox_preview_log_event("roads", "terrain hook reached: road meshes %s, lift %d, depth offset %d units, "
                               "slope %d.%02d%s", g_roads_on ? "on" : "off", g_roads_lift, bias, slope / 100,
                               slope % 100, g_roads_tint == 2 ? ", tinted by texture state (road_tint=2: green "
                               "loaded, red freed, yellow not in the manager, white no texture)"
                               : g_roads_tint ? ", tinted (road_tint=1)" : "");
    }
    if (!g_roads_on || !g_xbox_mem_offset || slot < 0x10000u || slot > 0x03FFFF00u || g_esp < 0x20000u ||
        g_esp >= 0x4000000u)
        return 0;
    uint32_t patches = guest_u32(ROADS_PATCHES);
    if (patches != g_roads_map) {
        roads_release();
        roads_choose(patches);
        roads_hold();
    } else if (g_roads_used && roads_handles_moved()) {
        /* 0.480: same patches, new texture handles (a reload): pin the new ones */
        /* the old handles aren't released: after a reload they may name
         * other textures now (a reference too many only keeps one loaded) */
        xbox_preview_log_event("roads", "decal texture handles changed with the patches unchanged: pinning again");
        g_roads_held_count = 0;
        roads_hold();
    }
    if (g_roads_used) {
        /* 0.486: freed held textures, every 3 s and after a gap in drawing */
        uint64_t now = GetTickCount64();
        int again = g_roads_drawn_ms && now - g_roads_drawn_ms > 1500u;
        g_roads_drawn_ms = now;
        if (again || now - g_roads_checked_ms >= 3000u) {
            g_roads_checked_ms = now;
            roads_check_held(again);
        }
    }
    if (!g_roads_section || !g_roads_index)
        return 0;
    /* 0.416: the patch's key is the cache's (0x1EFFA0: u16 keys at cache + 8,
     * slot i at cache + 0x108 + i * 0xB0); 0.412-0.415 read slot + 8, part of
     * the slot itself, and found a road patch about once an hour */
    uint32_t cache = guest_u32(ROADS_CACHE);
    if (cache < 0x10000u || slot < cache + 0x108u || (slot - cache - 0x108u) % 0xB0u ||
        (slot - cache - 0x108u) / 0xB0u >= 64u)
        return 0;
    unsigned key = roads_g16(cache + 8u + 2u * ((slot - cache - 0x108u) / 0xB0u)), px = key >> 8, pz = key & 0xFFu;
    if (px >= g_roads_side || pz >= g_roads_side)
        return 0;
    *px_out = px;
    *pz_out = pz;
    {
        static unsigned seen;
        if (seen < 6u) {
            seen++;
            xbox_preview_log_event("roads", "patch %u,%u drawn (slot %u): %s", px, pz,
                                   (slot - cache - 0x108u) / 0xB0u,
                                   g_roads_index[pz * g_roads_side + px] ? "has road meshes" : "no road meshes");
        }
    }
    return g_roads_index[pz * g_roads_side + px];
}

/* 0x21E234 (foundry 0.413), before a patch's decals are drawn: the decal
 * textures the road meshes replace (the section's hide mask: a "mesh" road's
 * own, laid as decals too as the fallback for road_meshes=0) are left out on
 * patches with road meshes, by blanking their strips' starts in the cache
 * slot while its decals draw. */
void recomp_roads_hide(uint32_t slot)
{
    unsigned px, pz;
    g_roads_hid_slot = 0;
    if (!roads_patch(slot, &px, &pz) || !g_roads_hide)
        return;
    /* 0.417: only while this patch's decals draw; recomp_roads_draw puts the
     * starts back (left blank, the slot's eviction skipped their texture
     * references' release) */
    for (unsigned t = 0; t < 16u; t++) {
        memcpy(&g_roads_hid_start[t], guest_ptr(slot + 0x4Cu + 2u * t), 2);
        if (g_roads_hide & (1u << t)) {
            int16_t none = -1;
            memcpy(guest_ptr(slot + 0x4Cu + 2u * t), &none, 2);
        }
    }
    g_roads_hid_slot = slot;
}

void recomp_roads_draw(uint32_t slot)
{
    unsigned px, pz;
    if (g_roads_hid_slot == slot) {
        for (unsigned t = 0; t < 16u; t++)
            memcpy(guest_ptr(slot + 0x4Cu + 2u * t), &g_roads_hid_start[t], 2);
        g_roads_hid_slot = 0;
    }
    uint32_t off = roads_patch(slot, &px, &pz);
    if (!off)
        return;
    const uint8_t *s = g_roads_section, *p = s + off;
    unsigned batches = roads_u16(p + 4), drawn = 0;
    off += 8;
    recomp_saved_guest_cpu_context saved;
    recomp_save_guest_cpu_context(&saved);
    uint32_t stack = (saved.esp - 0x4000u) & ~15u, scratch = (saved.esp - 0x3F00u) & ~15u;
    if (g_roads_offset)
        roads_push_offset(stack, g_roads_offset);
    for (unsigned b = 0; b < batches; b++) {
        const uint8_t *h = s + off;
        unsigned dtex = h[0], verts = roads_u32(h + 4);
        g_roads_tint_colour = h[1] >= 4u ? 0xFF00FFFFu : 0xFFFF00FFu;      /* road_tint: junctions cyan */
        const uint8_t *v = h + 8;
        off += 8 + verts * 16u;
        uint32_t tex = dtex < 16 ? guest_u32(ROADS_DTEX + 4u * dtex) : 0;
        if (g_roads_tint == 2) {
            /* 0.489: road_tint=2, each batch by its texture's state in the
             * manager (a junction drawn red is a freed texture; green and
             * still sand without the tint is something else, a stage state) */
            const uint32_t e = roads_tex_entry(tex);
            g_roads_tint_colour = !tex ? 0xFFFFFFFFu : !e ? 0xFFFFFF00u : roads_tex_loaded(e) ? 0xFF00FF00u
                                                                                              : 0xFFFF0000u;
            static uint32_t said_state[16];
            if (dtex < 16u && said_state[dtex] != g_roads_tint_colour) {
                said_state[dtex] = g_roads_tint_colour;
                xbox_preview_log_sample("roads", "road_tint=2: slot %u (handle %08X, entry %08X) now %s", dtex, tex,
                                        e, !tex ? "no texture" : !e ? "not in the manager"
                                           : roads_tex_loaded(e) ? "loaded" : "freed");
            }
        }
        if (!tex || verts < 3)
            continue;
        uint32_t set[2] = {0, tex};
        roads_guest_call(stack, 0x002112D0u, 2, set);          /* SetTexture(0, tex) */
        for (unsigned at = 0; at + 3 <= verts; at += ROADS_CHUNK) {
            unsigned n = verts - at < ROADS_CHUNK ? (verts - at) / 3u * 3u : ROADS_CHUNK;
            for (unsigned i = 0; i < n; i++)
                roads_vertex(v + (size_t)(at + i) * 16u, (int)px, (int)pz, (uint8_t *)guest_ptr(scratch + i * 16u));
            uint32_t draw[4] = {5u /* D3DPT_TRIANGLELIST */, n, scratch, 16u};
            roads_guest_call(stack, 0x0028A990u, 4, draw);      /* DrawVerticesUP */
            drawn += n;
        }
    }
    if (g_roads_offset)
        roads_push_offset(stack, 0u);
    uint32_t stream[2] = {0, guest_u32(slot + 4u)};
    roads_guest_call(stack, 0x002105A0u, 2, stream);           /* the patch's own stream back */
    recomp_restore_guest_cpu_context(&saved);
    if (g_roads_logged < 4u) {
        g_roads_logged++;
        xbox_preview_log_event("roads", "patch %u,%u: %u batches, %u vertices drawn", px, pz, batches, drawn);
    }
}
#endif
