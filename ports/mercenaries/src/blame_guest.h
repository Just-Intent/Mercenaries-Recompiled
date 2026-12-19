/* foundry 0.604: who really did it.
 *
 * No bullet, rocket, grenade, bomb or blast names an attacker in its damage
 * record (+0x30 is 0 in all of them; only a melee blow's is set), so the base
 * TakeDamage (0x14720) guesses one (0x141E0): whoever the stimulus list has
 * near the victim, scored by distance and by how his side gets on with the
 * victim's. A player sitting still beside a fight was charged for other
 * people's kills (the big mod, 2026-12-19: kills 60 to 100 m away turned a
 * faction hostile and cancelled a contract).
 *
 * This keeps, for each shot, who fired it, and lets the guess name the player
 * only when it can be true:
 *  - every weapon launches through 0x34BD0, which asks whether its shooter is
 *    the player (+0xF0: him, or a vehicle he is in) right after the spawn:
 *    recomp_blame_fired tags the ammo with that answer and the shooter;
 *  - anything spawned (0x174480) while a tagged thing acts is tagged the same
 *    (a cluster's bomblets, the aircraft a marker calls); what an aircraft the
 *    player called fires is the player's for 5 minutes;
 *  - the calls that make ammo hit or go off run with its tag as the current
 *    source; damage done meanwhile notes the victim's "last hurt by", and a
 *    vehicle, barrel or building going off has the source that hurt it last
 *    (in the 2 minutes before).
 * Only blame that would fall on the player is changed. Pure guest reads and
 * static tables of words; tested by scripts/test_blame.py. */
enum { BLAME_NONE = 0, BLAME_PLAYER = 1, BLAME_OTHER = 2 };
enum { BT_FIRED = 0, BT_HURT = 1 };
enum { BR_OBJ = 0, BR_HANDLE = 1, BR_KIND = 2, BR_ACTOR = 3, BR_AHANDLE = 4, BR_MS = 5 };
#define BLAME_ROWS 16384u
#define BLAME_WAYS 8u
#define BLAME_MARKS 32u
#define BLAME_DEPTH 64u

static uint32_t g_blame_rows[2][BLAME_ROWS][6];
static uint32_t g_blame_stack[BLAME_DEPTH][5];
static uint32_t g_blame_depth, g_blame_blasts;
/* the current source: kind, the shooter and its handle; the thing acting, and the function */
static uint32_t g_blame_kind, g_blame_actor, g_blame_ahandle, g_blame_obj, g_blame_fn;
static float g_blame_mark_x[BLAME_MARKS], g_blame_mark_z[BLAME_MARKS], g_blame_mark_r[BLAME_MARKS];
static uint32_t g_blame_mark_ms[BLAME_MARKS], g_blame_mark_life[BLAME_MARKS], g_blame_mark_n;

/* an object's handle (its node at +8, +0x28), 0 for none */
static uint32_t blame_handle(uint32_t p)
{
    if (!p || !recomp_guard_guest_span(p, 0x10u))
        return 0;
    const uint32_t node = guest_u32(p + 8u);
    if (!node || !recomp_guard_guest_span(node, 0x2Cu))
        return 0;
    return guest_u32(node + 0x28u);
}

static uint32_t blame_slot(uint32_t obj)
{
    return (((obj >> 4) * 2654435761u) >> 16) % (BLAME_ROWS - BLAME_WAYS);
}

static int blame_find(uint32_t table, uint32_t obj)
{
    if (!obj)
        return -1;
    const uint32_t s = blame_slot(obj);
    for (uint32_t i = 0; i < BLAME_WAYS; i++) {
        if (g_blame_rows[table][s + i][BR_OBJ] == obj) {
            const uint32_t h = g_blame_rows[table][s + i][BR_HANDLE];
            /* tagged before it had a handle: the pointer alone */
            if (!h || h == blame_handle(obj))
                return (int)(s + i);
            return -1;
        }
    }
    return -1;
}

static void blame_set(uint32_t table, uint32_t obj, uint32_t kind, uint32_t actor, uint32_t ahandle, uint32_t now)
{
    if (!obj)
        return;
    const uint32_t s = blame_slot(obj);
    uint32_t best = s, oldest = 0;
    for (uint32_t i = 0; i < BLAME_WAYS; i++) {
        const uint32_t o = g_blame_rows[table][s + i][BR_OBJ];
        if (o == obj) {
            best = s + i;
            break;
        }
        /* free or its object gone: first choice; else the oldest, the
         * player's last (a charge he planted before a long fight) */
        uint32_t age = now - g_blame_rows[table][s + i][BR_MS];
        if (g_blame_rows[table][s + i][BR_KIND] == BLAME_PLAYER)
            age = age >> 12;
        if (!o || g_blame_rows[table][s + i][BR_HANDLE] != blame_handle(o))
            age = 0xFFFFFFFFu;
        if (age > oldest) {
            oldest = age;
            best = s + i;
        }
    }
    g_blame_rows[table][best][BR_OBJ] = obj;
    g_blame_rows[table][best][BR_HANDLE] = blame_handle(obj);
    g_blame_rows[table][best][BR_KIND] = kind;
    g_blame_rows[table][best][BR_ACTOR] = actor;
    g_blame_rows[table][best][BR_AHANDLE] = ahandle;
    g_blame_rows[table][best][BR_MS] = now;
}

/* a place the player's doing reached: damage near it for a while may be his */
static void blame_mark(float x, float z, float radius, uint32_t life, uint32_t now)
{
    const uint32_t i = g_blame_mark_n % BLAME_MARKS;
    g_blame_mark_n++;
    g_blame_mark_x[i] = x;
    g_blame_mark_z[i] = z;
    g_blame_mark_r[i] = radius;
    g_blame_mark_ms[i] = now;
    g_blame_mark_life[i] = life;
}

static int blame_near_mark(float x, float z, uint32_t now)
{
    for (uint32_t i = 0; i < BLAME_MARKS; i++) {
        if (i >= g_blame_mark_n || now - g_blame_mark_ms[i] > g_blame_mark_life[i])
            continue;
        const float dx = x - g_blame_mark_x[i], dz = z - g_blame_mark_z[i];
        if (dx * dx + dz * dz <= g_blame_mark_r[i] * g_blame_mark_r[i])
            return 1;
    }
    return 0;
}

/* 0x34BD0: a weapon's ammo, just spawned; player: the game's own answer (+0xF0) */
static void blame_fired(uint32_t ammo, uint32_t shooter, uint32_t player, uint32_t now)
{
    uint32_t kind = player ? BLAME_PLAYER : BLAME_OTHER;
    if (!player) {
        const int r = blame_find(BT_FIRED, shooter);
        if (r >= 0 && g_blame_rows[BT_FIRED][r][BR_KIND] == BLAME_PLAYER &&
            now - g_blame_rows[BT_FIRED][r][BR_MS] < 300000u)
            kind = BLAME_PLAYER;
    }
    blame_set(BT_FIRED, ammo, kind, shooter, blame_handle(shooter), now);
}

/* 0x174480: anything spawned */
static void blame_spawned(uint32_t obj, uint32_t now)
{
    if (!obj || g_blame_kind == BLAME_NONE)
        return;
    blame_set(BT_FIRED, obj, g_blame_kind, g_blame_actor, g_blame_ahandle, now);
    if (g_blame_kind == BLAME_PLAYER && g_blame_obj && recomp_guard_guest_span(g_blame_obj, 0xF0u))
        blame_mark(guest_f32(g_blame_obj + 0xE0u), guest_f32(g_blame_obj + 0xE8u), 150.0f, 90000u, now);
}

/* obj acts (fn): ammo has its own tag or none; a chain (a vehicle or a barrel
 * going off) what hurt it last, else whatever is acting already */
static void blame_enter(uint32_t obj, uint32_t fn, uint32_t chain, uint32_t now)
{
    if (g_blame_depth < BLAME_DEPTH) {
        g_blame_stack[g_blame_depth][0] = g_blame_kind;
        g_blame_stack[g_blame_depth][1] = g_blame_actor;
        g_blame_stack[g_blame_depth][2] = g_blame_ahandle;
        g_blame_stack[g_blame_depth][3] = g_blame_obj;
        g_blame_stack[g_blame_depth][4] = g_blame_fn;
    }
    g_blame_depth++;
    const uint32_t table = chain ? BT_HURT : BT_FIRED;
    int r = blame_find(table, obj);
    /* a car he scratched long ago and a script blows up now isn't his */
    if (chain && r >= 0 && now - g_blame_rows[table][r][BR_MS] > 120000u)
        r = -1;
    g_blame_obj = obj;
    g_blame_fn = fn;
    if (r >= 0) {
        g_blame_kind = g_blame_rows[table][r][BR_KIND];
        g_blame_actor = g_blame_rows[table][r][BR_ACTOR];
        g_blame_ahandle = g_blame_rows[table][r][BR_AHANDLE];
    } else if (!chain) {
        g_blame_kind = BLAME_NONE;
        g_blame_actor = 0;
        g_blame_ahandle = 0;
    }
}

static void blame_leave(void)
{
    if (!g_blame_depth)
        return;
    g_blame_depth--;
    if (g_blame_depth < BLAME_DEPTH) {
        g_blame_kind = g_blame_stack[g_blame_depth][0];
        g_blame_actor = g_blame_stack[g_blame_depth][1];
        g_blame_ahandle = g_blame_stack[g_blame_depth][2];
        g_blame_obj = g_blame_stack[g_blame_depth][3];
        g_blame_fn = g_blame_stack[g_blame_depth][4];
    }
}

/* 0xB6460: an explosion at x, z, applied before it returns */
static void blame_blast(float x, float z, uint32_t now)
{
    g_blame_blasts++;
    if (g_blame_kind == BLAME_PLAYER)
        blame_mark(x, z, 40.0f, 20000u, now);
}

/* damage about to be charged: the victim's last known hurter */
static void blame_hurt(uint32_t victim, uint32_t attacker, uint32_t now)
{
    if (attacker) {
        if (recomp_guard_guest_span(attacker, 4u))
            blame_set(BT_HURT, victim, guest_u32(attacker) == 0x2E32B8u ? BLAME_PLAYER : BLAME_OTHER, attacker,
                      blame_handle(attacker), now);
    } else if (g_blame_kind != BLAME_NONE) {
        blame_set(BT_HURT, victim, g_blame_kind, g_blame_actor, g_blame_ahandle, now);
    }
}

/* why the verdict, for the log */
enum { BW_HIS = 0, BW_FIRER = 1, BW_OWN_SIDE = 2, BW_FIRER_GONE = 3, BW_NEAR_HIS = 4, BW_HURT_BY_HIM = 5,
       BW_CLOSE = 6, BW_NOBODY = 7 };
static uint32_t g_blame_why;

/* The guess named the player or his vehicle (guess): who is charged, 0 nobody. */
static uint32_t blame_judge(uint32_t victim, uint32_t guess, uint32_t now)
{
    if (g_blame_kind == BLAME_PLAYER) {
        g_blame_why = BW_HIS;
        return guess;
    }
    if (g_blame_kind == BLAME_OTHER) {
        const uint32_t a = g_blame_actor;
        if (!a || a == victim || a == guess || !g_blame_ahandle || !recomp_guard_guest_span(a, 0xF8u) ||
            blame_handle(a) != g_blame_ahandle || !(guest_f32(a + 0x98u) > 0.0f)) {
            g_blame_why = BW_FIRER_GONE;
            return 0;
        }
        /* a stray shot of his own side starts no feud */
        if (guest_u32(a + 0xF4u) == guest_u32(victim + 0xF4u)) {
            g_blame_why = BW_OWN_SIDE;
            return 0;
        }
        g_blame_why = BW_FIRER;
        return a;
    }
    const float x = guest_f32(victim + 0xE0u), z = guest_f32(victim + 0xE8u);
    if (blame_near_mark(x, z, now)) {
        g_blame_why = BW_NEAR_HIS;
        return guess;
    }
    const int r = blame_find(BT_HURT, victim);
    if (r >= 0 && g_blame_rows[BT_HURT][r][BR_KIND] == BLAME_PLAYER && now - g_blame_rows[BT_HURT][r][BR_MS] < 15000u) {
        g_blame_why = BW_HURT_BY_HIM;
        return guess;
    }
    /* not a blast, and no ammo: run over, knocked down, fallen. His if he's there. */
    if (!g_blame_blasts && !g_blame_fn) {
        const float dx = x - guest_f32(guess + 0xE0u), dz = z - guest_f32(guess + 0xE8u);
        if (dx * dx + dz * dz < 625.0f) {
            g_blame_why = BW_CLOSE;
            return guess;
        }
    }
    g_blame_why = BW_NOBODY;
    return 0;
}
