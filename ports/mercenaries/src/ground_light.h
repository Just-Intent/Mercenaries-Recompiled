/* The ground in the sky's light, and textures that glow (foundry 0.622).
 *
 * People, vehicles and models are lit by the sun and ambient colours of the
 * moment (vertex constants 1 to 3); the ground has its light baked in, and
 * its shader for blended layers (xboxTerr4Tex.xvu) passes that on as it is.
 * So as the game reads that shader in, it gets one more instruction, the one
 * the game's plain shader has: the vertex's colour times constant 0. The port
 * sets that constant to the ground's light, and scales the constant the
 * other ground passes (single layers, decals, roads) already use.
 * With no light set, both are what the game drew.
 *
 * A glowing texture's draw gets its light back: its colour constant times
 * the daylight over the light now.
 *
 * 0x87B710 'GRND', r g b (1: as baked); 0x87B720 r g b (daylight over the
 * light now), count at 0x87B72C; 0x87BA80 count times (texture's name hash,
 * strength). Foundry Console writes them (Foundry_SkyCycle). */
#ifndef GROUND_LIGHT_H
#define GROUND_LIGHT_H
#define GROUND_AT 0x87B710u
#define GROUND_TAG 0x47524E44u
#define GROUND_GLOW 0x87B720u
#define GROUND_LIST 0x87BA80u
#define GROUND_CONSTANT 0x87B7F0u    /* a constant's four floats, for the game to upload */
#define GROUND_GLOWS 64u

static int ground_shader_ready;
static void ground_put(uint32_t at, uint32_t v) { memcpy(guest_ptr(at), &v, 4); }
static void ground_putf(uint32_t at, float v) { memcpy(guest_ptr(at), &v, 4); }

/* A shader file in memory (its buffer has 16 bytes to spare). */
void recomp_ground_shader(uint32_t at, uint32_t bytes)
{
    static const uint32_t head[8] = {0u, 0x0043C01Bu, 0x0C36106Cu, 0x2F200FF8u,
                                     0u, 0x022226AAu, 0x0C36106Cu, 0x2140F81Cu};
    static const uint32_t colour[4] = {0u, 0x0040061Bu, 0x0C367000u, 0x2080F818u};   /* mul oD0, c[0], v3 */
    uint32_t last[4];
    if (at < 0x10000u || at > 0x03FFFE00u || bytes != 4u + 17u * 16u || guest_u32(at) != 0x00112078u) return;
    for (unsigned i = 0; i < 8; i++)
        if (guest_u32(at + 4u + 4u * i) != head[i]) return;
    for (unsigned i = 0; i < 4; i++) last[i] = guest_u32(at + 4u + 16u * 16u + 4u * i);
    if (!(last[3] & 1u)) return;                       /* the end's mark goes on the last one */
    for (unsigned i = 0; i < 4; i++) {
        ground_put(at + 4u + 16u * 16u + 4u * i, colour[i]);
        ground_put(at + 4u + 17u * 16u + 4u * i, last[i]);
    }
    ground_put(at, 0x00122078u);
    ground_shader_ready = 1;
}

static float ground_light(unsigned i)
{
    float v;
    if (guest_u32(GROUND_AT) != GROUND_TAG) return 1.0f;
    v = guest_f32(GROUND_AT + 4u + 4u * i);
    return v >= 0.0f && v <= 4.0f ? v : 1.0f;
}

/* The blended layers' constant 0, or 0 if their shader is still the game's. */
uint32_t recomp_ground_constant(void)
{
    if (!ground_shader_ready) return 0u;
    for (unsigned i = 0; i < 3; i++) ground_putf(GROUND_CONSTANT + 4u * i, ground_light(i));
    ground_putf(GROUND_CONSTANT + 12u, 1.0f);
    return GROUND_CONSTANT;
}

/* The other passes' constant 0, about to be uploaded. */
void recomp_ground_scale(uint32_t at)
{
    if (guest_u32(GROUND_AT) != GROUND_TAG) return;
    for (unsigned i = 0; i < 3; i++) ground_putf(at + 4u * i, guest_f32(at + 4u * i) * ground_light(i));
}

/* Whether a model shader (its file's memory at +0x104) goes by the ambient colour (constant 2). */
static int ground_lit(uint32_t shader)
{
    static uint32_t known[32];
    static unsigned char lit[32];
    static unsigned count;
    uint32_t file, n;
    int is = 0;
    for (unsigned i = 0; i < count; i++)
        if (known[i] == shader) return lit[i];
    if (shader < 0x10000u || shader > 0x03FFFE00u) return 0;
    file = guest_u32(shader + 0x104u);
    if (file < 0x10000u || file > 0x03FFF000u || (guest_u32(file) & 0xFFFFu) != 0x2078u) return 0;
    n = guest_u32(file) >> 16;
    for (uint32_t i = 0; i < n && i < 136u; i++)
        if ((guest_u32(file + 4u + 16u * i + 4u) >> 13 & 0xFFu) == 98u) is = 1;
    if (count < 32u) { known[count] = shader; lit[count++] = (unsigned char)is; }
    return is;
}

/* A model part about to be drawn: a colour constant for it, or 0 for its own. */
uint32_t recomp_ground_glow(uint32_t shader, uint32_t part)
{
    const uint32_t count = guest_u32(GROUND_GLOW + 12u);
    uint32_t texture, name, colour;
    if (guest_u32(GROUND_AT) != GROUND_TAG || !count || count > GROUND_GLOWS) return 0u;
    texture = guest_u32(part + 0x70u);
    if (texture < 0x10000u || texture > 0x03FFFF00u) return 0u;
    name = guest_u32(texture + 0x24u);
    for (uint32_t i = 0; i < count; i++) {
        float strength;
        if (guest_u32(GROUND_LIST + 8u * i) != name) continue;
        if (!ground_lit(shader)) return 0u;            /* always at its full brightness */
        strength = guest_f32(GROUND_LIST + 8u * i + 4u);
        colour = guest_u32(part + 0x78u);
        for (unsigned k = 0; k < 3; k++) {
            const float now = guest_f32(GROUND_GLOW + 4u * k), light = 1.0f + (now - 1.0f) * strength;
            ground_putf(GROUND_CONSTANT + 4u * k,
                            (float)(colour >> (8u * k) & 0xFFu) / 255.0f * (light > 0.0f && light < 40.0f ? light : 1.0f));
        }
        ground_putf(GROUND_CONSTANT + 12u, (float)(colour >> 24) / 255.0f);
        return GROUND_CONSTANT;
    }
    return 0u;
}
#endif
