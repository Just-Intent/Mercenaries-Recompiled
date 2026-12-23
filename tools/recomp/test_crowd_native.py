"""Crowds scaled (foundry 0.621): crowd_scale.h compiled alone against plain memory."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'ports/mercenaries/src/crowd_scale.h'

PRELUDE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static unsigned char memory[0x1000000];
static uint32_t guest_u32(uint32_t a) { uint32_t v; memcpy(&v, memory + a, 4); return v; }
static float guest_f32(uint32_t a) { float v; memcpy(&v, memory + a, 4); return v; }
static void put(uint32_t a, float v) { memcpy(memory + a, &v, 4); }
'''
HARNESS = r'''
int main(void)
{
    const uint32_t people = 0x3DC970u + 0x22D44u, cars = 0x3DC970u + 0x22CD0u, path = 0x500000u, zone = 0x600000u;
    const uint32_t tag = CROWD_TAG;
    unsigned sum = 0;
    put(path + 0x24u, 70.0f); put(zone + 4u, 30.0f);              /* 2 each: 70 m, 35 m apart */
    CHECK(recomp_crowd_spacing(35.0f, people) == 35.0f && recomp_crowd_target(0, path, zone, cars, 2) == 2);
    put(CROWD_AT + 4u, 0.5f); put(CROWD_AT + 8u, 0.0f);
    CHECK(recomp_crowd_spacing(35.0f, people) == 35.0f);          /* no tag: the game's */
    memcpy(memory + CROWD_AT, &tag, 4);
    CHECK(recomp_crowd_spacing(35.0f, people) == 70.0f && recomp_crowd_people_spacing(10.0f) == 20.0f);
    CHECK(recomp_crowd_spacing(35.0f, cars) == CROWD_NONE && recomp_crowd_target(0, path, zone, cars, 2) == 0);
    CHECK(recomp_crowd_target(0, path, zone, people, 2) == 1);
    put(CROWD_AT + 4u, 0.1f);                                     /* a fifth of one a route: one in five has one */
    for (int i = 0; i < 10000; i++) sum += recomp_crowd_target(0, path, zone, people, 2);
    CHECK(sum > 1800 && sum < 2200);
    put(CROWD_AT + 4u, 9.0f);
    CHECK(recomp_crowd_spacing(35.0f, people) == 35.0f);          /* nonsense: the game's */
    printf("PASS\n");
    return 0;
}
'''


class CrowdTest(unittest.TestCase):
    def test_native(self):
        cc = shutil.which('gcc') or shutil.which('clang')
        tools = sorted(Path('C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC').glob('*'))
        kits = sorted(Path('C:/Program Files (x86)/Windows Kits/10/Include').glob('10.*'))
        if not cc and not (tools and kits):
            self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'crowd.c'
            c.write_text(PRELUDE + HEADER.read_text(encoding='utf-8') + HARNESS, encoding='utf-8')
            exe = Path(d) / 'crowd.exe'
            if cc:
                subprocess.run([cc, '-O1', '-Wall', '-Werror=implicit', str(c), '-o', str(exe), '-lm'], check=True)
            else:
                vc, inc = tools[-1], kits[-1]
                lib = inc.parents[1] / 'Lib' / inc.name
                env = dict(os.environ, INCLUDE=f"{vc / 'include'};{inc / 'ucrt'}",
                           LIB=f"{vc / 'lib/x64'};{lib / 'ucrt/x64'};{lib / 'um/x64'}")
                built = subprocess.run([str(vc / 'bin/Hostx64/x64/cl.exe'), '/nologo', '/O1', '/W3', 'crowd.c', '/Fe:crowd.exe'],
                                       cwd=d, env=env, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            try:
                out = subprocess.run([str(exe)], cwd=d, capture_output=True, text=True)
            except OSError as e:
                self.skipTest(f'this PC does not run new programs ({e})')
            self.assertEqual((out.returncode, out.stdout.strip()), (0, 'PASS'), out.stderr)


if __name__ == '__main__':
    unittest.main()
