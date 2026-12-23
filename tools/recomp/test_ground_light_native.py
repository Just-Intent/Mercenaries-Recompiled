"""The ground in the sky's light (foundry 0.622): ground_light.h compiled alone against plain memory."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'ports/mercenaries/src/ground_light.h'

PRELUDE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static unsigned char memory[0x1000000];
static uint32_t guest_u32(uint32_t a) { uint32_t v; memcpy(&v, memory + a, 4); return v; }
static float guest_f32(uint32_t a) { float v; memcpy(&v, memory + a, 4); return v; }
static void *guest_ptr(uint32_t a) { return memory + a; }
static void put(uint32_t a, float v) { memcpy(memory + a, &v, 4); }
'''
HARNESS = r'''
static void put32(uint32_t a, uint32_t v) { memcpy(memory + a, &v, 4); }
static int close_(float a, float b) { return a - b < 0.001f && b - a < 0.001f; }
int main(void)
{
    static const uint32_t head[8] = {0u, 0x0043C01Bu, 0x0C36106Cu, 0x2F200FF8u, 0u, 0x022226AAu, 0x0C36106Cu, 0x2140F81Cu};
    const uint32_t file = 0x500000u, tag = GROUND_TAG, shader = 0x600000u, plain = 0x601000u, part = 0x610000u, texture = 0x620000u;
    CHECK(recomp_ground_constant() == 0);                          /* the game's shader: left alone */
    put32(file, 0x00112078u);
    for (unsigned i = 0; i < 8; i++) put32(file + 4 + 4 * i, head[i]);
    for (unsigned i = 8; i < 64; i++) put32(file + 4 + 4 * i, 0x1000u + 2u * i);
    put32(file + 4 + 4 * 64, 0); put32(file + 4 + 4 * 65, 0x222002u); put32(file + 4 + 4 * 66, 7u); put32(file + 4 + 4 * 67, 0x20703861u);
    recomp_ground_shader(file, 272);                               /* another size: not it */
    CHECK(guest_u32(file) == 0x00112078u);
    recomp_ground_shader(file, 276);
    CHECK(guest_u32(file) == 0x00122078u && guest_u32(file + 4 + 4 * 65) == 0x0040061Bu && !(guest_u32(file + 4 + 4 * 67) & 1u));
    CHECK(guest_u32(file + 4 + 4 * 69) == 0x222002u && guest_u32(file + 4 + 4 * 71) == 0x20703861u);
    CHECK(guest_u32(file + 4 + 4 * 63) == 0x1000u + 126u);
    CHECK(recomp_ground_constant() == GROUND_CONSTANT && guest_f32(GROUND_CONSTANT) == 1.0f);    /* no light set: as baked */
    put(0x700000u, 0.5f); recomp_ground_scale(0x700000u); CHECK(guest_f32(0x700000u) == 0.5f);
    put32(GROUND_AT, tag); put(GROUND_AT + 4, 0.25f); put(GROUND_AT + 8, 0.5f); put(GROUND_AT + 12, 1.0f);
    recomp_ground_scale(0x700000u); CHECK(guest_f32(0x700000u) == 0.125f);
    CHECK(recomp_ground_constant() && guest_f32(GROUND_CONSTANT + 4) == 0.5f && guest_f32(GROUND_CONSTANT + 12) == 1.0f);
    /* glow: a lit shader has the ambient constant (2, 98 in its file), a plain one not */
    put32(shader + 0x104, 0x630000u); put32(0x630000u, 0x00012078u); put32(0x630008u, 98u << 13);
    put32(plain + 0x104, 0x640000u); put32(0x640000u, 0x00012078u); put32(0x640008u, 96u << 13);
    put32(part + 0x70, texture); put32(part + 0x78, 0xFF8080FFu); put32(texture + 0x24, 0x1234u);
    CHECK(!recomp_ground_glow(shader, part));
    put32(GROUND_GLOW + 12, 2); put(GROUND_GLOW, 4.0f); put(GROUND_GLOW + 4, 2.0f); put(GROUND_GLOW + 8, 1.0f);
    put32(GROUND_LIST, 0x99u); put32(GROUND_LIST + 8, 0x1234u); put(GROUND_LIST + 12, 1.0f);
    CHECK(recomp_ground_glow(shader, part) && close_(guest_f32(GROUND_CONSTANT), 4.0f) && close_(guest_f32(GROUND_CONSTANT + 4), 256.0f / 255.0f));
    CHECK(close_(guest_f32(GROUND_CONSTANT + 12), 1.0f) && !recomp_ground_glow(plain, part));
    put32(texture + 0x24, 0x77u); CHECK(!recomp_ground_glow(shader, part));
    printf("PASS\n");
    return 0;
}
'''


class GroundLightTest(unittest.TestCase):
    def test_native(self):
        cc = shutil.which('gcc') or shutil.which('clang')
        tools = sorted(Path('C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC').glob('*'))
        kits = sorted(Path('C:/Program Files (x86)/Windows Kits/10/Include').glob('10.*'))
        if not cc and not (tools and kits):
            self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'ground.c'
            c.write_text(PRELUDE + HEADER.read_text(encoding='utf-8') + HARNESS, encoding='utf-8')
            exe = Path(d) / 'ground.exe'
            if cc:
                subprocess.run([cc, '-O1', '-Wall', '-Werror=implicit', str(c), '-o', str(exe), '-lm'], check=True)
            else:
                vc, inc = tools[-1], kits[-1]
                lib = inc.parents[1] / 'Lib' / inc.name
                env = dict(os.environ, INCLUDE=f"{vc / 'include'};{inc / 'ucrt'}",
                           LIB=f"{vc / 'lib/x64'};{lib / 'ucrt/x64'};{lib / 'um/x64'}")
                built = subprocess.run([str(vc / 'bin/Hostx64/x64/cl.exe'), '/nologo', '/O1', '/W3', 'ground.c', '/Fe:ground.exe'],
                                       cwd=d, env=env, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            try:
                out = subprocess.run([str(exe)], cwd=d, capture_output=True, text=True)
            except OSError as e:
                self.skipTest(f'this PC does not run new programs ({e})')
            self.assertEqual((out.returncode, out.stdout.strip()), (0, 'PASS'), out.stderr)


if __name__ == '__main__':
    unittest.main()
