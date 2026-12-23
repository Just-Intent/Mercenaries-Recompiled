/* A mod's own loading pictures (foundry 0.620).
 *
 * Retail picks each loading picture by name (0x10C410: a kind, 0 to 9, and a
 * buffer): kind 6 is a random ls01..ls83 in the game's language, asked for by
 * Level_Load (0x184890) and every 13 s after it
 * (0x10D1A0) until the level is in; 8 is the main menu's, 9 a new game's. A
 * mod's loading/<map>/ pictures are streamed textures of their own, listed in
 * DATAxbox\foundry\loading.txt, one "<map> <texture>" a line (0.623: a
 * stage's has " <n> <contract>" after it: the highest n whose contract is
 * done in the save shows in place of the map's others). While that map
 * loads, kind 6 gives one of them; every other load keeps retail's.
 *
 * A save from a new map loads twice: retail resumes its own map (sw), and the
 * mod's script goes on to the new one. The save's script values are back
 * before Level_Load starts (0x18BCB0), so the first load knows too: free roam
 * on foundry_free_map, or a contract on foundry_play_map (as the scripts'
 * foundry_ResumeFreeMap and foundry_ResumeNewMap decide). */
#define LOADPIC_MAX 1024u
#define LOADPIC_NAME 40u                    /* 0x10D040's buffer holds 60 */
#define LOADPIC_FREE_MAP 0x84270AF0u        /* foundry_free_map */
#define LOADPIC_PLAY_MAP 0x68545540u        /* foundry_play_map */
#define LOADPIC_ACCEPTED 0x4C713AB3u        /* mission_accepted */
#define LOADPIC_SW 0x4A5220AFu
#define LOADPIC_NW 0x4A364A32u
void merc_plugins_note(const char *line);

static struct { uint32_t map, done; unsigned stage; char map_name[LOADPIC_NAME], name[LOADPIC_NAME]; uint8_t shown; } *g_loadpic;
static unsigned g_loadpic_count;
static unsigned g_loadpic_stage;            /* and which stage's, 0 the map's own */
static uint32_t g_loadpic_map;              /* the map whose pictures this load shows, 0 retail's */

static uint32_t loadpic_hash(const char *s)
{
    uint32_t h = 2166136261u;
    if (!*s) return 0;
    for (; *s; s++) h = (h ^ (uint8_t)((uint8_t)*s | 0x20u)) * 16777619u;
    return h;
}

static void loadpic_read(void)
{
    static int tried;
    WCHAR path[MAX_PATH];
    char line[200];
    if (tried) return;
    tried = 1;
    if (!xbox_translate_path("D:\\DATAxbox\\foundry\\loading.txt", path, MAX_PATH)) return;
    FILE *f = _wfopen(path, L"r");
    if (!f) return;
    g_loadpic = calloc(LOADPIC_MAX, sizeof(*g_loadpic));
    while (g_loadpic && g_loadpic_count < LOADPIC_MAX && fgets(line, sizeof(line), f)) {
        char map[LOADPIC_NAME], name[LOADPIC_NAME], after[LOADPIC_NAME], key[LOADPIC_NAME + 16];
        unsigned stage = 0;
        const int got = line[0] == '#' ? 0 : sscanf(line, "%39s %39s %u %39s", map, name, &stage, after);
        if (got != 2 && (got != 4 || !stage)) continue;
        g_loadpic[g_loadpic_count].stage = got == 4 ? stage : 0;
        g_loadpic[g_loadpic_count].done = 0;
        if (got == 4) {
            snprintf(key, sizeof(key), "foundry_done_%s", after);
            g_loadpic[g_loadpic_count].done = loadpic_hash(key);
        }
        g_loadpic[g_loadpic_count].map = loadpic_hash(map);
        strcpy(g_loadpic[g_loadpic_count].map_name, map);
        strcpy(g_loadpic[g_loadpic_count].name, name);
        g_loadpic_count++;
    }
    fclose(f);
}

static unsigned loadpic_of(uint32_t map, unsigned stage, const char **name)
{
    unsigned n = 0;
    for (unsigned i = 0; map && i < g_loadpic_count; i++)
        if (g_loadpic[i].map == map && g_loadpic[i].stage == stage) {
            if (name) *name = g_loadpic[i].map_name;
            n++;
        }
    return n;
}

/* a script value's text (0x121BD0), or NULL */
static const char *loadpic_value(uint32_t key)
{
    const uint32_t self = 0x414150u, base = guest_u32(self + 0x3008u);
    for (uint32_t i = 0; base && i < 0x7FFu; i++)
        if (guest_u32(self + 0x1008u + 4u * i) == key) {
            const uint32_t at = *(volatile uint16_t *)guest_ptr(self + 6u + 2u * i);
            return at ? (const char *)guest_ptr(base + at) : NULL;
        }
    return NULL;
}

/* the map's pictures as far as this save has got: the stage they're of, and
 * how many there are (none: the game's) */
static unsigned loadpic_now(uint32_t map, const char **name)
{
    unsigned stage = 0;
    for (unsigned i = 0; map && i < g_loadpic_count; i++)
        if (g_loadpic[i].map == map && g_loadpic[i].stage > stage && loadpic_value(g_loadpic[i].done))
            stage = g_loadpic[i].stage;
    g_loadpic_stage = stage;
    return loadpic_of(map, stage, name);
}

/* Level_Load begins: whose pictures this load shows */
void recomp_loading_level(uint32_t level)
{
    const char *why = "", *name = "";
    char line[200], of[40] = "";
    loadpic_read();
    g_loadpic_map = 0;
    g_loadpic_stage = 0;
    if (!g_loadpic_count) return;
    if (loadpic_now(level, &name))
        g_loadpic_map = level;
    else if (level == LOADPIC_SW || level == LOADPIC_NW) {
        const char *to = loadpic_value(loadpic_value(LOADPIC_ACCEPTED) ? LOADPIC_PLAY_MAP : LOADPIC_FREE_MAP);
        const uint32_t map = to ? loadpic_hash(to) : 0;
        if (loadpic_now(map, &name)) {
            g_loadpic_map = map;
            why = ", on the way to it";
        }
    }
    if (g_loadpic_stage) snprintf(of, sizeof(of), ", stage %u", g_loadpic_stage);
    if (g_loadpic_map)
        snprintf(line, sizeof(line), "loading pictures: level %08X shows %s's own (%u of them%s)%s", level, name,
                 loadpic_of(g_loadpic_map, g_loadpic_stage, NULL), of, why);
    else
        snprintf(line, sizeof(line), "loading pictures: level %08X shows the game's", level);
    merc_plugins_note(line);
}

/* 0x10C410 asks for a name: nonzero once a mod's is in the buffer */
int recomp_loading_picture(uint32_t kind, uint32_t buffer)
{
    static uint32_t seed;
    static int last = -1;
    unsigned left = 0, pick;
    if (kind == 8u || kind == 9u) g_loadpic_map = 0;    /* the main menu, a new game */
    if (kind != 6u || !g_loadpic_map) return 0;
    for (int again = 0; !left && again < 2; again++) {  /* each once before any comes again */
        for (unsigned i = 0; i < g_loadpic_count; i++)
            if (g_loadpic[i].map == g_loadpic_map && g_loadpic[i].stage == g_loadpic_stage) {
                if (again) g_loadpic[i].shown = (int)i == last && loadpic_of(g_loadpic_map, g_loadpic_stage, NULL) > 1u;
                left += !g_loadpic[i].shown;
            }
    }
    if (!left) return 0;
    seed = (seed ^ GetTickCount()) * 1664525u + 1013904223u;
    pick = (seed >> 8) % left;
    for (unsigned i = 0; i < g_loadpic_count; i++) {
        if (g_loadpic[i].map != g_loadpic_map || g_loadpic[i].stage != g_loadpic_stage || g_loadpic[i].shown || pick--) continue;
        g_loadpic[i].shown = 1;
        last = (int)i;
        strcpy((char *)guest_ptr(buffer), g_loadpic[i].name);
        xbox_preview_log_event("loading-picture", "%s", g_loadpic[i].name);
        return 1;
    }
    return 0;
}
