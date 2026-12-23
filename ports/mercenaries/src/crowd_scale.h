/* How many people and vehicles the traffic zones keep about (foundry 0.621).
 *
 * A zone's Density (+4) and CivDensity (+0x27C) are the metres of route each
 * one gets, so higher is emptier. A route is people's when its network
 * (route +8) is the manager's +0x22D44, else vehicles'. The scale divides the
 * metres where the game reads them: 0x16BDA0 (the routes coming into range),
 * 0x16A800 (civilians on foot) and 0x16B870 (the first fill, after a jump of
 * the camera), which rounds each route up to a whole one, so a scale under 1
 * rounds by chance there instead. A zone's own numbers are never changed: a
 * script and a save see what they set.
 *
 * 0x87B700 'CRWD', people, vehicles: Foundry_CrowdScale (Foundry Console). */
#ifndef CROWD_SCALE_H
#define CROWD_SCALE_H
#define CROWD_AT 0x87B700u
#define CROWD_TAG 0x43525744u
#define CROWD_PEOPLE 0x22D44u
#define CROWD_MANAGER 0x3DC970u
#define CROWD_NONE 1.0e12f           /* metres each: nobody */

static float crowd_scale(uint32_t network)
{
    float scale;
    if (guest_u32(CROWD_AT) != CROWD_TAG) return 1.0f;
    scale = guest_f32(CROWD_AT + (network == CROWD_MANAGER + CROWD_PEOPLE ? 4u : 8u));
    return scale >= 0.0f && scale <= 2.0f ? scale : 1.0f;
}

float recomp_crowd_spacing(float metres, uint32_t network)
{
    const float scale = crowd_scale(network);
    if (scale == 1.0f) return metres;
    return scale > 0.0f ? metres / scale : CROWD_NONE;
}

float recomp_crowd_people_spacing(float metres)
{
    return recomp_crowd_spacing(metres, CROWD_MANAGER + CROWD_PEOPLE);
}

static uint32_t recomp_crowd_target(uint32_t manager, uint32_t path, uint32_t zone, uint32_t network, uint32_t target)
{
    static uint32_t seed = 0x2545F491u;
    const float scale = crowd_scale(network);
    float want;
    (void)manager;
    if (scale == 1.0f || path < 0x10000u || path > 0x03FFFFF8u || zone < 0x10000u || zone > 0x03FFFFF8u)
        return target;
    if (scale == 0.0f) return 0u;
    want = guest_f32(path + 0x24u) * scale / (guest_f32(zone + 4u) + 5.0f);
    if (!(want >= 0.0f) || want > 1000.0f) return target;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (uint32_t)(want + (float)(seed & 0xFFFFu) / 65536.0f);
}
#endif
