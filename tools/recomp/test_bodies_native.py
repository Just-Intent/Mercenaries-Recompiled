"""The kept dead (foundry 0.617): recomp_manual.c's own block, compiled alone
against plain memory: which body goes for room, awake and asleep, the "die on
sleeping" flag taken off, and the count of the dead by faction and area."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'ports/mercenaries/src/recomp_manual.c'

PRELUDE = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef unsigned long long ULONGLONG;
static unsigned char memory[0x1000000];
static ULONGLONG now_ms = 1000;
static ULONGLONG GetTickCount64(void) { return now_ms; }
static void *guest_ptr(uint32_t a) { return memory + a; }
static uint32_t guest_u32(uint32_t a) { uint32_t v; memcpy(&v, memory + a, 4); return v; }
static float guest_f32(uint32_t a) { float v; memcpy(&v, memory + a, 4); return v; }
static uint8_t guest_u8(uint32_t a) { return memory[a]; }
static int recomp_guard_guest_span(uint32_t p, uint32_t n) { return p >= 0x10000u && p + n <= sizeof(memory); }
static void xbox_preview_log_sample(const char *a, const char *b, ...) { (void)a; (void)b; }
static uint32_t recomp_corpse_fifo(void) { return guest_u32(0x87BF0C) ? guest_u32(0x87BF0C) : 10u; }
'''

HARNESS = r'''
static void w32(uint32_t a, uint32_t v) { memcpy(memory + a, &v, 4); }
static void wf(uint32_t a, float v) { memcpy(memory + a, &v, 4); }
#define ACTOR(i) (0x100000u + 0x1000u * (i))
#define RECORD(i) (0x400000u + 0x100u * (i))
/* the game's own list, as 0x4D110 links it (at the end) */
static void link_all(const int *who, int n)
{
    uint32_t at = 0x30D4C0u;
    for (int i = 0; i < n; i++) {
        const uint32_t node = ACTOR(who[i]) + 0x694u;
        w32(at + 4, node); w32(node + 8, ACTOR(who[i])); at = node;
    }
    w32(at + 4, 0x30D4C0u);
    w32(0x30D4D0u, (uint32_t)n);
}
static uint32_t is_dead = 1;
static void die(int i, float x, float z, float seen, uint32_t mask)
{
    w32(ACTOR(i) + 8, RECORD(i)); wf(ACTOR(i) + 0xE0, x); wf(ACTOR(i) + 0xE8, z); wf(ACTOR(i) + 0x154, seen);
    wf(RECORD(i) + 8, x); wf(RECORD(i) + 0x10, z); w32(RECORD(i) + 0x28, 1000u + i); memory[RECORD(i) + 0x30] = 0x30;
    recomp_corpse_note(ACTOR(i), mask, is_dead);
}
int main(void)
{
    const uint32_t civ = 0x80, nk = 4;
    const int all[] = {1, 2, 3, 4};
    g_ai_player_seen = 1;
    /* retail's: the first one, only when full, and the flag left alone */
    w32(0x87BF0C, 4);
    for (int i = 1; i <= 4; i++) die(i, 10.0f * i, 0, -1, i == 4 ? civ : nk);
    assert(memory[RECORD(1) + 0x30] == 0x30);
    link_all(all, 3); assert(!recomp_corpse_evict(ACTOR(9)));
    link_all(all, 4); assert(recomp_corpse_evict(ACTOR(9)) == ACTOR(1));
    assert(!recomp_corpse_evict_asleep());
    /* a new level, the dead kept there */
    w32(0x87B600, 0); memory[0x87BF03] = 1;
    memset(memory + 0x87B610, 0, 32 + 4);
    die(1, 50, 0, -1, nk);
    assert(g_body_count == 1 && memory[RECORD(1) + 0x30] == 0x10);
    now_ms += 60000; die(2, 55, 0, -1, civ); die(3, 300, 0, 1, civ); die(4, 20, 0, -1, civ);
    die(4, 20, 0, -1, civ);                                  /* back from sleep: not a new one */
    assert(g_body_count == 4 && guest_u32(0x87B610 + 28) == 3 && guest_u32(0x87B610 + 8) == 1 && guest_u32(0x87B630) == 4);
    assert(recomp_corpse_evict(ACTOR(9)) == ACTOR(1));       /* 50 m and 12 for its minute, against 55 */
    now_ms += 1; g_bodies[0].since = now_ms;
    assert(recomp_corpse_evict(ACTOR(9)) == ACTOR(2));       /* the farther; 3 is in sight */
    memory[0x87B608] = 1;
    assert(recomp_corpse_evict(ACTOR(9)) == ACTOR(1));       /* civilians' last */
    /* asleep: past the cap, the farthest of them, civilians' last */
    w32(0x87B604, 2);
    memory[RECORD(2) + 0x30] |= 8; memory[RECORD(3) + 0x30] |= 8;
    assert(!recomp_corpse_evict_asleep());
    memory[RECORD(4) + 0x30] |= 8;
    assert(recomp_corpse_evict_asleep() == RECORD(3));
    memory[RECORD(1) + 0x30] |= 8;
    assert(recomp_corpse_evict_asleep() == RECORD(1));
    memory[RECORD(1) + 0x30] |= 4;                           /* destroyed */
    assert(recomp_corpse_evict_asleep() == RECORD(3));
    recomp_body_log();
    /* counted within an area only */
    memset(memory + 0x87B610, 0, 36); wf(0x87B634, 100); wf(0x87B638, 0); wf(0x87B63C, 50);
    die(5, 120, 0, 1, civ); die(6, 151, 0, 1, civ);
    assert(guest_u32(0x87B610 + 28) == 1 && guest_u32(0x87B630) == 1);
    /* subdued: noted, not counted, not taken asleep, the flag kept; then killed */
    is_dead = 0; wf(0x87B63C, 0);
    die(8, 5000, 0, 1, civ);
    assert(guest_u32(0x87B630) == 1 && memory[RECORD(8) + 0x30] == 0x30);
    memory[RECORD(8) + 0x30] |= 8; memory[RECORD(1) + 0x30] &= ~4;
    assert(recomp_corpse_evict_asleep() != RECORD(8));
    is_dead = 1; die(8, 5000, 0, 1, civ);
    assert(guest_u32(0x87B630) == 2 && memory[RECORD(8) + 0x30] == 0x10);
    /* a new level starts the list again */
    w32(0x87B600, 0); die(7, 1, 1, 1, 0);
    assert(g_body_count == 1);
    for (int i = 0; i < 5000; i++) { w32(RECORD(7) + 0x28, 9000u + i); recomp_corpse_note(ACTOR(7), 0, 1); }
    assert(g_body_count == 1);
    puts("PASS");
    return 0;
}
'''


class Bodies(unittest.TestCase):
    def test_which_body_goes(self):
        text = SOURCE.read_text(encoding='utf-8')
        block = text[text.index('static float g_ai_player_x, g_ai_player_z;'):text.index("/* the scheduler's budget in seconds")]
        cc = shutil.which('gcc') or shutil.which('clang')
        tools = sorted(Path('C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC').glob('*'))
        kits = sorted(Path('C:/Program Files (x86)/Windows Kits/10/Include').glob('10.*'))
        if not cc and not (tools and kits):
            self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'bodies.c'
            c.write_text(PRELUDE + block + HARNESS, encoding='utf-8')
            exe = Path(d) / 'bodies.exe'
            if cc:
                subprocess.run([cc, '-O1', '-Wall', '-Werror=implicit', str(c), '-o', str(exe), '-lm'], check=True)
            else:
                vc, inc = tools[-1], kits[-1]
                lib = inc.parents[1] / 'Lib' / inc.name
                env = dict(os.environ, INCLUDE=f"{vc / 'include'};{inc / 'ucrt'}",
                           LIB=f"{vc / 'lib/x64'};{lib / 'ucrt/x64'};{lib / 'um/x64'}")
                built = subprocess.run([str(vc / 'bin/Hostx64/x64/cl.exe'), '/nologo', '/O1', '/W3', 'bodies.c', '/Fe:bodies.exe'],
                                       cwd=d, env=env, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            try:
                out = subprocess.run([str(exe)], capture_output=True, text=True)
            except OSError as e:
                self.skipTest(f'this PC does not run new programs ({e})')
            self.assertEqual((out.returncode, out.stdout.strip()), (0, 'PASS'), out.stderr)


if __name__ == '__main__':
    unittest.main()
