"""A mod's own loading pictures (foundry 0.620): loading_pictures.h compiled
alone against plain memory: whose pictures a level load shows, and each of
them once before any comes again."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'ports/mercenaries/src/loading_pictures.h'

PRELUDE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#define MAX_PATH 260
typedef wchar_t WCHAR;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\\n", __LINE__, #x); return 1; } } while (0)
static unsigned char memory[0x1000000];
static uint32_t now_ms = 77;
static uint32_t GetTickCount(void) { return now_ms += 13; }
static void *guest_ptr(uint32_t a) { return memory + a; }
static uint32_t guest_u32(uint32_t a) { uint32_t v; memcpy(&v, memory + a, 4); return v; }
static int xbox_translate_path(const char *p, WCHAR *out, unsigned n) { (void)p; (void)n; wcscpy(out, L"loading.txt"); return 1; }
#ifndef _WIN32
static FILE *_wfopen(const WCHAR *p, const WCHAR *m) { (void)p; (void)m; return fopen("loading.txt", "r"); }
#endif
static void xbox_preview_log_event(const char *a, const char *b, ...) { (void)a; (void)b; }
static char noted[256];
void merc_plugins_note(const char *line) { strcpy(noted, line); }
'''

HARNESS = r'''
static uint32_t at = 0x10u, slot;
static void value(uint32_t key, const char *text)       /* as 0x121C20 keeps one */
{
    uint32_t base = 0x500000u, i = slot++ * 7u;
    memcpy(memory + 0x414150u + 0x3008u, &base, 4);
    memcpy(memory + 0x414150u + 0x1008u + 4u * i, &key, 4);
    memory[0x414150u + 6u + 2u * i] = (unsigned char)at;
    memory[0x414150u + 7u + 2u * i] = (unsigned char)(at >> 8);
    strcpy((char *)memory + base + at, text);
    at += (uint32_t)strlen(text) + 1u;
}
static void forget(void) { memset(memory + 0x414150u, 0, 0x3000); slot = 0; }
#define TEXT ((char *)memory + 0x600000u)
#define ASK(kind) (memory[0x600000u] = 0, recomp_loading_picture(kind, 0x600000u))
int main(void)
{
    const uint32_t isle = loadpic_hash("Isle");
    CHECK(loadpic_hash("sw") == LOADPIC_SW && loadpic_hash("nw") == LOADPIC_NW);
    CHECK(loadpic_hash("foundry_free_map") == LOADPIC_FREE_MAP && loadpic_hash("foundry_play_map") == LOADPIC_PLAY_MAP);
    CHECK(loadpic_hash("mission_accepted") == LOADPIC_ACCEPTED);
    CHECK(!ASK(6));                                      /* before any level */
    recomp_loading_level(isle);
    CHECK(strstr(noted, "isle's own (3 of them)"));
    for (int round = 0; round < 50; round++) {           /* each once a round, none twice in a row */
        static char before[64];
        int seen = 0;
        for (int i = 0; i < 3; i++) {
            CHECK(ASK(6) && !strncmp(TEXT, "load_isle_", 10) && strcmp(TEXT, before));
            strcpy(before, TEXT);
            seen |= 1 << (TEXT[10] - 'a');
        }
        CHECK(seen == 7 || round);
    }
    CHECK(!ASK(5) && !ASK(1) && ASK(6));                 /* the others are the game's */
    CHECK(!ASK(8) && !ASK(6));                           /* back at the main menu */
    recomp_loading_level(LOADPIC_SW); CHECK(!ASK(6));    /* a save of the game's own */
    value(LOADPIC_FREE_MAP, "isle");
    recomp_loading_level(LOADPIC_SW); CHECK(ASK(6) && strstr(noted, "on the way"));
    recomp_loading_level(0xC0498FD3u); CHECK(!ASK(6));   /* a new game */
    recomp_loading_level(LOADPIC_SW); CHECK(ASK(6)); CHECK(!ASK(9) && !ASK(6));
    value(LOADPIC_ACCEPTED, "1.000000");                 /* a contract on the game's map */
    recomp_loading_level(LOADPIC_SW); CHECK(!ASK(6));
    value(LOADPIC_PLAY_MAP, "isle");                     /* and one on the new map */
    recomp_loading_level(LOADPIC_SW); CHECK(ASK(6));
    forget();
    value(LOADPIC_FREE_MAP, "other");                    /* a map without pictures */
    recomp_loading_level(LOADPIC_SW); CHECK(!ASK(6));
    recomp_loading_level(loadpic_hash("solo"));          /* one picture: again and again */
    CHECK(ASK(6) && !strcmp(TEXT, "load_solo_x"));
    CHECK(ASK(6) && !strcmp(TEXT, "load_solo_x"));
    /* 0.623: stages: the highest whose contract is done, in place of the others */
    forget();
    CHECK(loadpic_hash("foundry_done_isle_a2") == g_loadpic[5].done && g_loadpic[5].stage == 2);
    recomp_loading_level(isle); CHECK(strstr(noted, "(3 of them)"));
    value(loadpic_hash("foundry_done_isle_a1"), "1.000000");
    recomp_loading_level(isle); CHECK(strstr(noted, "(1 of them, stage 1)") && ASK(6) && !strcmp(TEXT, "load_isle_1_d"));
    value(loadpic_hash("foundry_done_isle_a2"), "1.000000");
    recomp_loading_level(isle); CHECK(strstr(noted, "(2 of them, stage 2)"));
    for (int i = 0; i < 20; i++) CHECK(ASK(6) && !strncmp(TEXT, "load_isle_2_", 12));
    value(LOADPIC_FREE_MAP, "isle");                     /* a save made there, on its way */
    recomp_loading_level(LOADPIC_SW); CHECK(strstr(noted, "stage 2), on the way"));
    recomp_loading_level(loadpic_hash("late")); CHECK(!ASK(6));   /* only a stage's, not yet */
    puts("PASS");
    return 0;
}
'''


class LoadingPictures(unittest.TestCase):
    def test_whose_pictures(self):
        cc = shutil.which('gcc') or shutil.which('clang')
        tools = sorted(Path('C:/Program Files (x86)/Microsoft Visual Studio/2022/BuildTools/VC/Tools/MSVC').glob('*'))
        kits = sorted(Path('C:/Program Files (x86)/Windows Kits/10/Include').glob('10.*'))
        if not cc and not (tools and kits):
            self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'loading.txt').write_text('isle load_isle_a\nisle load_isle_b\nsolo load_solo_x\nisle load_isle_c\n'
                                                 'isle load_isle_1_d 1 isle_a1\nisle load_isle_2_e 2 isle_a2\n'
                                                 'isle load_isle_2_f 2 isle_a2\nlate load_late_1_g 1 isle_a9\n')
            c = Path(d) / 'loading.c'
            c.write_text(PRELUDE + HEADER.read_text(encoding='utf-8') + HARNESS, encoding='utf-8')
            exe = Path(d) / 'loading.exe'
            if cc:
                subprocess.run([cc, '-O1', '-Wall', '-Werror=implicit', str(c), '-o', str(exe), '-lm'], check=True)
            else:
                vc, inc = tools[-1], kits[-1]
                lib = inc.parents[1] / 'Lib' / inc.name
                env = dict(os.environ, INCLUDE=f"{vc / 'include'};{inc / 'ucrt'}",
                           LIB=f"{vc / 'lib/x64'};{lib / 'ucrt/x64'};{lib / 'um/x64'}")
                built = subprocess.run([str(vc / 'bin/Hostx64/x64/cl.exe'), '/nologo', '/O1', '/W3', 'loading.c', '/Fe:loading.exe'],
                                       cwd=d, env=env, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            try:
                out = subprocess.run([str(exe)], cwd=d, capture_output=True, text=True)
            except OSError as e:
                self.skipTest(f'this PC does not run new programs ({e})')
            self.assertEqual((out.returncode, out.stdout.strip()), (0, 'PASS'), out.stderr)


if __name__ == '__main__':
    unittest.main()
