/* A host-owned camera pose. Retail camera states continue updating so disabling
 * this override restores the live player/vehicle camera without stale pointers. */
#include "free_cam.h"
#include "recomp_controls.h"
#include "recomp/recomp_types.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
static volatile LONG requested;
static volatile LONG time_mode; /* 0 normal, 1 frozen, 2 twenty percent */
static LONG resume_mode;
static uint32_t tick_remainder;
static LONG clock_generation;
static volatile LONG generation;
static LONG pose_generation;
static int initialized;
static uint32_t state_owner;
static XBOX_GAMEPAD input;
static float position[3], yaw, pitch, roll;
static float test_pose[5];
static int test_pose_pending;
/* Overhead capture tour (foundry 0.411). capture_tour.txt beside the exe:
 *   height H      metres (world y) the camera sits at; default 120
 *   wait S        seconds at each point before its frame is saved (streaming); default 5
 *   yaw D         degrees; 0 puts world -z at the image's top and +x at its right
 *   x z [h]       a point, optionally with its own height
 * ('#' starts a comment; beside the exe, or in the game folder when the
 * launcher runs it from mod-cache). The free camera visits each point looking straight
 * down and saves the frame to captures\tour-<time>\NNN_x<x>_z<z>_h<h>.bmp,
 * with tour.txt listing each. F11 (Free Cam off) or a cutscene stops it. */
#define TOUR_MAX 4096
static float tour_points[TOUR_MAX][3];
static unsigned tour_count, tour_index;
static volatile LONG tour_active;
static float tour_wait = 5.f, tour_yaw;
static ULONGLONG tour_arrived;
static int tour_saved;
static char tour_dir[MAX_PATH];
static FILE *tour_log;
static void tour_stop(const char *why)
{
    if (!InterlockedExchange(&tour_active, 0))
        return;
    if (tour_log) {
        fprintf(tour_log, "# %s after %u of %u points\n", why, tour_index, tour_count);
        fclose(tour_log);
        tour_log = NULL;
    }
    fprintf(stderr, "[CAPTURE-TOUR] %s after %u of %u points: %s\n", why, tour_index, tour_count, tour_dir);
}
int recomp_freecam_tour_active(void)
{
    return InterlockedCompareExchange(&tour_active, 0, 0) != 0;
}
/* Reads the list and starts; message says what happened (for the menu's status line). */
int recomp_freecam_tour_start(char *message, size_t size)
{
    char exe[MAX_PATH], path[MAX_PATH], line[256];
    float height = 120.f;
    DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(exe, '\\') : NULL;
    if (recomp_freecam_tour_active()) {
        tour_stop("stopped from the menu");
        recomp_freecam_set(0);
        snprintf(message, size, "Capture tour stopped.");
        return 0;
    }
    if (!slash) {
        snprintf(message, size, "Capture tour: no exe path.");
        return 0;
    }
    slash[1] = 0;
    /* 0.413: the launcher runs the exe from <game>\mod-cache\<hash>\runtime\;
     * the list and the pictures belong in <game> (where the package puts
     * capture_tour.txt and Collect-Logs looks) */
    {
        char *cache = strstr(exe, "\\mod-cache\\");
        if (cache)
            cache[1] = 0;
    }
    snprintf(path, sizeof(path), "%scapture_tour.txt", exe);
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(message, size, "Capture tour: no capture_tour.txt beside the exe.");
        return 0;
    }
    tour_count = 0;
    tour_wait = 5.f;
    tour_yaw = 0.f;
    while (fgets(line, sizeof(line), f)) {
        float a, b, c;
        char *hash = strchr(line, '#');
        if (hash)
            *hash = 0;
        if (sscanf(line, " height %f", &a) == 1) { if (isfinite(a)) height = a; continue; }
        if (sscanf(line, " wait %f", &a) == 1) { if (isfinite(a) && a >= .5f && a <= 120.f) tour_wait = a; continue; }
        if (sscanf(line, " yaw %f", &a) == 1) { if (isfinite(a)) tour_yaw = a * 0.01745329252f; continue; }
        int got = sscanf(line, " %f %f %f", &a, &b, &c);
        if (got >= 2 && tour_count < TOUR_MAX && isfinite(a) && isfinite(b)) {
            tour_points[tour_count][0] = a;
            tour_points[tour_count][1] = got == 3 && isfinite(c) ? c : height;
            tour_points[tour_count][2] = b;
            tour_count++;
        }
    }
    fclose(f);
    if (!tour_count) {
        snprintf(message, size, "Capture tour: capture_tour.txt has no points (lines of x z).");
        return 0;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(path, sizeof(path), "%scaptures", exe);
    CreateDirectoryA(path, NULL);
    snprintf(tour_dir, sizeof(tour_dir), "%scaptures\\tour-%04u%02u%02u-%02u%02u%02u", exe, t.wYear, t.wMonth,
             t.wDay, t.wHour, t.wMinute, t.wSecond);
    CreateDirectoryA(tour_dir, NULL);
    snprintf(path, sizeof(path), "%s\\tour.txt", tour_dir);
    tour_log = fopen(path, "w");
    if (tour_log)
        fprintf(tour_log, "# capture tour: %u points, wait %.1f s, yaw %.1f deg (image top = world -z at yaw 0, "
                "right = +x); camera looks straight down\n# index file x z height\n", tour_count, tour_wait,
                tour_yaw / 0.01745329252f);
    tour_index = 0;
    tour_saved = 0;
    tour_arrived = 0;
    InterlockedExchange(&tour_active, 1);
    recomp_freecam_set(1);
    snprintf(message, size, "Capture tour: %u points, about %u s. Saving to captures\\%s.", tour_count,
             (unsigned)(tour_count * (tour_wait + .5f)), strrchr(tour_dir, '\\') + 1);
    fprintf(stderr, "[CAPTURE-TOUR] %u points, wait %.1f s: %s\n", tour_count, tour_wait, tour_dir);
    return 1;
}
/* One step of the tour, on the camera thread: returns 1 while it owns the pose. */
static int tour_step(void)
{
    extern void d3d8_DebugQueueFrameCapture(const char *path);
    if (!recomp_freecam_tour_active())
        return 0;
    ULONGLONG now = GetTickCount64();
    if (tour_index >= tour_count) {
        tour_stop("finished");
        recomp_freecam_set(0);
        return 0;
    }
    const float *p = tour_points[tour_index];
    position[0] = p[0];
    position[1] = p[1];
    position[2] = p[2];
    yaw = tour_yaw;
    pitch = 1.570796327f;            /* straight down */
    roll = 0.f;
    if (!tour_arrived)
        tour_arrived = now;
    if (!tour_saved && now - tour_arrived >= (ULONGLONG)(tour_wait * 1000.f)) {
        char file[MAX_PATH + 96];
        snprintf(file, sizeof(file), "%s\\%03u_x%.0f_z%.0f_h%.0f.bmp", tour_dir, tour_index, p[0], p[2], p[1]);
        d3d8_DebugQueueFrameCapture(file);
        if (tour_log) {
            fprintf(tour_log, "%u %s %.2f %.2f %.2f\n", tour_index, strrchr(file, '\\') + 1, p[0], p[2], p[1]);
            fflush(tour_log);
        }
        tour_saved = 1;
    } else if (tour_saved && now - tour_arrived >= (ULONGLONG)(tour_wait * 1000.f) + 500u) {
        tour_index++;                /* the capture is taken at the next shown frame */
        tour_saved = 0;
        tour_arrived = 0;
    }
    return 1;
}
int recomp_freecam_enabled(void)
{
    return InterlockedCompareExchange(&requested, 0, 0) != 0;
}
void recomp_freecam_set(int enabled)
{
    /* UI only requests a mode; guest memory is touched on the camera thread. */
    if (!enabled) {
        tour_stop("Free Cam turned off");
        InterlockedExchange(&time_mode, 0);
        resume_mode = 0;
    }
    if (InterlockedExchange(&requested, enabled != 0) != (enabled != 0))
        InterlockedIncrement(&generation);
}
float recomp_freecam_time_scale(void)
{
    if (!recomp_freecam_enabled())
        return 1.f;
    LONG mode = InterlockedCompareExchange(&time_mode, 0, 0);
    return mode == 1 ? 0.f : mode == 2 ? .2f : 1.f;
}
void recomp_freecam_time_key(unsigned key)
{
    if (!recomp_freecam_enabled())
        return;
    LONG mode = InterlockedCompareExchange(&time_mode, 0, 0);
    if (key == '1') {
        if (mode == 1)
            mode = resume_mode;
        else {
            resume_mode = mode;
            mode = 1;
        }
    } else if (key == '2') {
        mode = mode == 2 ? 0 : 2;
        resume_mode = 0;
    }
    InterlockedExchange(&time_mode, mode);
}
uint32_t recomp_freecam_game_ticks(uint32_t ticks)
{
    /* Leave the authored time-base rate intact (pause/cinematics own it).
     * Only scale incoming game ticks; the no-pause clock receives all ticks. */
    if (MEM32(0x413F6Cu) != 0x4249D707u)
        recomp_freecam_set(0);
    LONG gen = InterlockedCompareExchange(&generation, 0, 0);
    if (clock_generation != gen) {
        tick_remainder = 0;
        clock_generation = gen;
    }
    float rate = recomp_freecam_time_scale();
    if (rate == 1.f) {
        tick_remainder = 0;
        return ticks;
    }
    if (rate == 0.f)
        return 0;
    uint64_t scaled = (uint64_t)ticks + tick_remainder;
    tick_remainder = (uint32_t)(scaled % 5u);
    return (uint32_t)(scaled / 5u);
}
void recomp_freecam_context(uint32_t main_state)
{
    /* Isolated developer regression only: same mode request as the checkbox. */
    static const char *test_path;
    static int checked;
    static unsigned sequence;
    static ULONGLONG last_poll;
    if (!checked) {
        checked = 1;
        if (getenv("MERCENARIES_TEST_ISOLATE_INPUT"))
            test_path = getenv("MERCENARIES_TEST_FREECAM_FILE");
    }
    if (test_path && GetTickCount64() - last_poll >= 100) {
        last_poll = GetTickCount64();
        FILE *f = fopen(test_path, "r");
        if (f) {
            unsigned next, enabled;
            float pose[5];
            int fields = fscanf(f, "%u %u %f %f %f %f %f", &next, &enabled, &pose[0], &pose[1],
                                &pose[2], &pose[3], &pose[4]);
            if (fields >= 2 && next > sequence && enabled <= 1) {
                if (fields == 7 && enabled && isfinite(pose[0]) && isfinite(pose[1]) &&
                    isfinite(pose[2]) && isfinite(pose[3]) && isfinite(pose[4])) {
                    memcpy(test_pose, pose, sizeof(pose));
                    test_pose_pending = 1;
                }
                sequence = next;
                recomp_freecam_set(enabled);
                fprintf(stderr, "[FREECAM-TEST] seq=%u enabled=%u\n", next, enabled);
            }
            fclose(f);
        }
    }
    if (main_state != 0x4249D707u)
        recomp_freecam_set(0);
}
void recomp_freecam_input(XBOX_INPUT_STATE *state, int gameplay, int blocked)
{
    memset(&input, 0, sizeof(input));
    if (!recomp_freecam_enabled() || !gameplay)
        return;
    if (!blocked)
        input = state->Gamepad;
    /* Keep Pause available. All movement/actions belong to the camera. */
    WORD pause = state->Gamepad.wButtons & 0x10;
    memset(&state->Gamepad, 0, sizeof(state->Gamepad));
    state->Gamepad.wButtons = pause;
}
static float stick(SHORT value)
{
    float v = (float)value / 32767.f, a = fabsf(v);
    if (a <= .24f)
        return 0.f;
    return copysignf(fminf(1.f, (a - .24f) / .76f), v);
}
void recomp_freecam_camera(uint32_t camera, uint32_t matrix, float dt)
{
    if (!recomp_freecam_enabled()) {
        initialized = 0;
        return;
    }
    if (camera < 0x10000u || camera > 0x03ffff00u || matrix < 0x10000u || matrix > 0x03ffffc0u)
        return;
    uint32_t owner = MEM32(camera + 0x24u);
    LONG gen = InterlockedCompareExchange(&generation, 0, 0);
    if (initialized && pose_generation == gen && owner != state_owner) {
        /* A cutscene/death/scope transition owns its camera. Do not override it. */
        tour_stop("a cutscene or camera change took over");
        recomp_freecam_set(0);
        initialized = 0;
        memset(&input, 0, sizeof(input));
        return;
    }
    if (!initialized || pose_generation != gen) {
        for (unsigned i = 0; i < 3; i++)
            position[i] = MEMF(matrix + 0x30u + 4 * i);
        float by = MEMF(matrix + 0x24u);
        if (!isfinite(by))
            return;
        pitch = asinf(fmaxf(-1.f, fminf(1.f, by)));
        yaw = atan2f(MEMF(matrix + 0x20u), MEMF(matrix + 0x28u));
        roll = 0.f;
        state_owner = owner;
        pose_generation = gen;
        initialized = 1;
    }
    if (test_pose_pending) {
        memcpy(position, test_pose, 3 * sizeof(float));
        yaw = test_pose[3];
        pitch = test_pose[4];
        roll = 0.f;
        test_pose_pending = 0;
    }
    /* Camera movement uses the unpaused clock, including during a full freeze. */
    dt = MEMF(0x413F98u);
    if (!isfinite(dt) || dt < 0)
        dt = 0;
    if (dt > .1f)
        dt = .1f;
    float mx = 0, my = 0;
    int touring = tour_step();
    recomp_controls_freecam_look(&mx, &my);
    if (touring) {
        memset(&input, 0, sizeof(input));   /* the tour owns the pose; sticks and mouse do nothing */
        mx = my = 0;
    }
    yaw -= stick(input.sThumbRX) * 2.f * dt + mx;
    pitch -= stick(input.sThumbRY) * 2.f * dt;
    pitch += my;
    if (!touring)
        pitch = fmaxf(-1.553343f, fminf(1.553343f, pitch));
    yaw = remainderf(yaw, 6.283185307f);
    /* Q/E bank around the viewing axis at 60 degrees per real-time second. */
    roll = remainderf(roll + recomp_controls_freecam_roll() * 1.047197551f * dt, 6.283185307f);
    float sy = sinf(yaw), cy = cosf(yaw), sp = sinf(pitch), cp = cosf(pitch);
    float right[3] = {cy, 0, -sy}, up[3] = {-sy * sp, cp, -cy * sp},
          back[3] = {sy * cp, sp, cy * cp};
    float sr = sinf(roll), cr = cosf(roll);
    for (unsigned i = 0; i < 3; i++) {
        float r = right[i], u = up[i];
        right[i] = r * cr + u * sr;
        up[i] = u * cr - r * sr;
    }
    float x = stick(input.sThumbLX), z = stick(input.sThumbLY);
    float y = (input.bAnalogButtons[0] / 255.f) - ((input.wButtons & 0x40) ? 1.f : 0.f);
    float length = sqrtf(x * x + y * y + z * z);
    if (length > 1) {
        x /= length;
        y /= length;
        z /= length;
    }
    for (unsigned i = 0; i < 3; i++) {
        position[i] += 20.f * dt * (right[i] * x - back[i] * z + (i == 1 ? y : 0));
        MEMF(matrix + 4 * i) = right[i];
        MEMF(matrix + 0x10 + 4 * i) = up[i];
        MEMF(matrix + 0x20 + 4 * i) = back[i];
        MEMF(matrix + 0x30 + 4 * i) = position[i];
    }
    MEMF(matrix + 0xC) = MEMF(matrix + 0x1C) = MEMF(matrix + 0x2C) = 0;
    MEMF(matrix + 0x3C) = 1;
}

/* Streaming is a second observer, not a replacement for the mercenary's camera.
 * A pending/new owner has no usable pose until the camera update publishes it. */
int recomp_freecam_focus(float position_out[3], float direction_out[3])
{
    if (!recomp_freecam_enabled() || !initialized ||
        pose_generation != InterlockedCompareExchange(&generation, 0, 0))
        return 0;
    float cp = cosf(pitch);
    for (unsigned i = 0; i < 3; i++) {
        if (!isfinite(position[i]))
            return 0;
        position_out[i] = position[i];
    }
    direction_out[0] = -sinf(yaw) * cp;
    direction_out[1] = -sinf(pitch);
    direction_out[2] = -cosf(yaw) * cp;
    return 1;
}
