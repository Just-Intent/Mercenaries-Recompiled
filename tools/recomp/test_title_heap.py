"""Play the title heap and the lower bank past the old 16,384-record limit.

The captured failure (2026-12-20): a map's and a contract's Lua objects, each a
lower-bank record of its own, filled the table, and the script that brings the
contracts back was refused 32 bytes with 4.7 MB free. No compiler needed: the
production C of both heaps is run by run_c.py.
"""
from pathlib import Path
import random
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from run_c import Program
except ImportError:                     # no pycparser
    Program = None

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'ports/mercenaries/src'
BASE, SIZE = 0x008D0000, 0x04000000 - 0x008D0000
MAIN = 35430 * 1024                     # the expanded main heap, as in the capture
PRELUDE = '''
static uint32_t g_memory_offset; static uint32_t g_recomp_current_func;
static uint32_t g_recomp_recent_game_func_idx; static uint32_t g_recomp_recent_game_funcs[256];
'''


def start(records=None):
    t = (ROOT / 'src/kernel/xbox_memory_layout.c').read_text(encoding='utf-8')
    bank = (PRELUDE + t[t.index('#define XBOX_HEAP_MAX_ALLOCS'):t.index('static void xbox_HeapCaptureOwner(')] +
            t[t.index('static xbox_heap_allocation *xbox_HeapAppendAllocation('):t.index('HANDLE xbox_GetMappingHandle(')])
    title = (SRC / 'title_heap.h').read_text(encoding='utf-8')
    # (the translator's realloc takes the count alone)
    title, n = re.subn(r'\(size_t\)capacity \* sizeof\(\*regions\)', 'capacity', title)
    assert n == 1
    defines = {'XBOX_HEAP_BASE': f'{BASE}u', 'XBOX_HEAP_SIZE': f'{SIZE}u', 'UINT32_MAX': '0xFFFFFFFFu',
               'XBOX_CPU_ALIAS_BASE': '0x80000000u', 'XBOX_CPU_ALIAS_END': '0xC0000000u', 'SRWLOCK_INIT': '0'}
    if records:
        defines['XBOX_HEAP_MAX_ALLOCS'] = str(records)
    return Program(bank + title, defines=defines, xbox_HeapCaptureOwner=lambda a: None, xbox_HeapTraceEnabled=lambda: 0,
                   xbox_HeapDumpCensus=lambda: None, xbox_GetGraphicsMemorySize=lambda: 0x04000000)


def title_start(p):
    assert p.xbox_HeapAlloc(0x100000, 4096) == BASE
    assert p.xbox_HeapAlloc(MAIN, 4096)


def regions(p):
    return p.g_merc_heap_regions[:p.g_merc_heap_region_count]


@unittest.skipUnless(Program, 'needs pycparser')
class TitleHeap(unittest.TestCase):
    def whole(self, p, live):
        """Every region's blocks cover it, no two free ones touch, the lists
        hold just the free ones, and the blocks in use are `live`'s."""
        seen = {}
        for r in regions(p):
            if r.tags is None:
                seen[r.start] = r.count * 16
                continue
            listed = {}
            for b, at in enumerate(r.bins):
                before = 0
                while at:
                    tag = r.tags[at - 1]
                    self.assertEqual((tag.prev, p.merc_heap_bin(tag.size)), (before, b))
                    listed[at - 1] = tag.size
                    before, at = at, tag.next
            i, free_before, count = 0, False, 0
            while i < r.count:
                size = r.tags[i].size
                n = size & 0x7FFFFFFF
                self.assertGreater(n, 0)
                self.assertEqual(r.tags[i + n - 1].foot, n)
                if size & 0x80000000:
                    seen[r.start + i * 16], free_before = n * 16, False
                    count += 1
                else:
                    self.assertFalse(free_before, 'two free blocks side by side')
                    self.assertEqual(listed.pop(i), n)
                    free_before = True
                i += n
            self.assertEqual((i, listed, count), (r.count, {}, r.live))
        self.assertEqual(seen, live)
        self.assertEqual(p.g_merc_heap_live, len(live))
        self.assertEqual(p.g_merc_heap_live_bytes, sum(live.values()))

    def test_past_the_old_limit(self):
        p = start()
        title_start(p)
        before = p.g_heap_record_count
        rng = random.Random(1)
        live = {}
        for _ in range(40000):
            n = rng.choice((16, 24, 32, 32, 40, 48, 64, 96, 160, 400))
            a = p.merc_heap_allocate(1, 0, n)
            self.assertTrue(a)
            live[a] = (n + 15) // 16 * 16
        self.whole(p, live)
        self.assertLess(p.g_heap_record_count, before + 30)         # (one each before)
        self.assertEqual(p.logs, [])
        # a Lua state closes: everything goes back but one chunk
        order = list(live)
        rng.shuffle(order)
        for a in order:
            self.assertEqual(p.merc_heap_free(a), 1)
        self.whole(p, {})
        self.assertEqual(len(regions(p)), 2)
        self.assertEqual(p.g_merc_heap_grown_bytes, 0x40000)
        self.assertEqual(p.merc_heap_free(order[0]), 0)             # not twice

    def test_random_play(self):
        p = start()
        title_start(p)
        rng = random.Random(7)
        live, marks = {}, {}

        def size():
            return int(rng.paretovariate(0.7) * 12) % 150000

        for step in range(20000):
            kind = rng.random()
            if kind < 0.5 or not live:
                n, flags = size(), rng.choice((0, 8))
                a = p.merc_heap_allocate(1, flags, n)
                if not a:
                    continue
                if flags:
                    self.assertFalse(any(p.memory[a:a + n]))
            else:
                a = rng.choice(list(live)) if step % 20 == 0 else next(iter(live))
                mark, old = marks[a]
                if kind < 0.7:
                    n = size()
                    b = p.merc_heap_reallocate(1, 8, a, n)
                    if not b:
                        continue
                    keep = min(old, n)
                    self.assertEqual(p.memory[b:b + keep], bytes([mark]) * keep)
                    self.assertFalse(any(p.memory[b + keep:b + n]))
                    del live[a], marks[a]
                    a = b
                else:
                    self.assertEqual(p.memory[a:a + old], bytes([mark]) * old)
                    self.assertEqual(p.merc_heap_free(a), 1)
                    del live[a], marks[a]
                    continue
            cap = [0]
            self.assertTrue(p.merc_heap_size(a, cap))
            self.assertGreaterEqual(cap[0], n)
            live[a], marks[a] = cap[0], (rng.randrange(1, 255), n)
            p.memory[a:a + n] = bytes([marks[a][0]]) * n
            if step % 2000 == 0:
                self.whole(p, live)
        self.whole(p, live)
        self.assertGreater(len(live), 500)
        spans = sorted(live.items())
        self.assertTrue(all(a + n <= b for (a, n), (b, _) in zip(spans, spans[1:])))

    def test_edges(self):
        p = start()
        title_start(p)
        self.assertEqual(p.merc_heap_free(0), 1)
        a = p.merc_heap_allocate(1, 0, 0xFF000)                     # the whole arena
        self.assertEqual(a, BASE + 0x1000)
        self.assertEqual(p.merc_heap_allocate(1, 0, 0xFFFFFFFF), 0)
        b = p.merc_heap_allocate(1, 0, 200000)                      # one of its own
        self.assertIsNone(regions(p)[1].tags)
        self.assertEqual(p.merc_heap_reallocate(1, 0x10, b, 300000), 0)
        self.assertEqual(p.merc_heap_reallocate(1, 0, b, 100), b)
        self.assertEqual((p.merc_heap_free(b + 16), p.merc_heap_free(b)), (0, 1))
        self.assertEqual(p.g_merc_heap_grown_bytes, 0)
        c = p.merc_heap_allocate(1, 0, 48)
        self.assertEqual((p.merc_heap_free(c + 16), p.merc_heap_free(c + 4), p.merc_heap_free(c)), (0, 0, 1))
        self.assertEqual(p.merc_heap_free(0x3000000), 0)
        p.merc_heap_free(a)
        a, b, c = (p.merc_heap_allocate(1, 0, 48) for _ in range(3))
        for x in (a, b):                                            # b joins a, before it
            self.assertEqual(p.merc_heap_free(x), 1)
        self.assertEqual((p.merc_heap_free(b), p.merc_heap_free(a), p.merc_heap_free(c)), (0, 0, 1))

    def test_no_room_for_a_chunk(self):
        """Only small holes left in the lower bank: smaller chunks, then blocks
        of their own, and nothing logged for the tries that had another way."""
        p = start()
        title_start(p)
        self.assertTrue(p.merc_heap_allocate(1, 0, 0xFF000))
        holes = [(p.xbox_HeapAlloc(n, 16), p.xbox_HeapAlloc(16, 16))[0] for n in (70000, 20000, 4096, 4096)]
        while p.xbox_HeapFrontierBytes() > 0:
            self.assertTrue(p.xbox_HeapAlloc(min(p.xbox_HeapFrontierBytes(), 0x400000), 4))
        for h in holes:
            p.xbox_HeapFree(h)
        got = []
        while True:
            a = p.merc_heap_allocate(1, 0, 1000)
            if not a:
                break
            got.append(a)
        self.assertGreater(len(got), 85)                            # (of 98 KB)
        self.assertEqual({r.count * 16 for r in regions(p)[1:]}, {1008, 0x4000, 0x10000})
        self.assertEqual(sum('OUT OF MEMORY' in x for x in p.logs), 1)
        self.assertIn('no block big enough', p.logs[0])
        for a in got:
            self.assertEqual(p.merc_heap_free(a), 1)
        self.assertLessEqual(len(regions(p)), 2)

    def test_lower_bank_past_the_old_limit(self):
        p = start()
        title_start(p)
        got = [p.xbox_HeapAlloc(32, 16) for _ in range(20000)]
        self.assertTrue(all(got) and len(set(got)) == 20000)
        self.assertEqual(p.g_heap_record_count, 20002)
        for a in got[10000:10050:2]:
            p.xbox_HeapFree(a)
        self.assertEqual(p.g_heap_free_count, 25)
        self.assertEqual(p.xbox_HeapAlloc(32, 16), got[10000])
        text = [None]
        p.xbox_HeapRecords(text, 128)
        self.assertRegex(text[0], r'^20002 records \(most 20002 of 131072\), free middle \d+ KB, 24 free blocks$')

    def test_no_records_left(self):
        p = start(records=16)
        a = p.xbox_HeapAlloc(4096, 16)
        self.assertTrue(all(p.xbox_HeapAlloc(64, 16) for _ in range(15)))
        p.xbox_HeapFree(a)                                          # a hole; every record taken
        self.assertEqual((p.g_heap_record_count, p.g_heap_free_count), (16, 1))
        middle = p.xbox_HeapFrontierBytes()
        b = p.xbox_HeapAlloc(32, 16)                                # (refused before)
        self.assertEqual((b, p.xbox_HeapGetAllocationSize(b), p.xbox_HeapGetRequestedSize(b)), (a, 4096, 32))
        self.assertEqual(p.xbox_HeapAlloc(32, 16), 0)               # the middle is free, but couldn't be recorded
        self.assertEqual(p.xbox_HeapFrontierBytes(), middle)
        self.assertIn('NO RECORDS LEFT; records 16 of 16', p.logs[0])
        p.xbox_HeapFree(b)
        self.assertEqual(p.xbox_HeapAlloc(4096, 16), a)             # whole again

    def test_lower_bank_random_play(self):
        """Blocks of both kinds, each tracked once, in a table too small for them."""
        p = start(records=60)
        rng = random.Random(3)
        live, refused = {}, 0
        for _ in range(6000):
            if rng.random() < 0.55 or not live:
                n = rng.choice((32, 100, 5000, 70000, 900000))
                if rng.random() < 0.3:
                    a = p.xbox_HeapAllocPageRounded(n, rng.choice((4096, 16384)))
                else:
                    a = p.xbox_HeapAlloc(n, 16)
                if a:
                    live[a] = p.xbox_HeapGetAllocationSize(a)
                    self.assertGreaterEqual(live[a], n)
                else:
                    refused += 1
            else:
                a = rng.choice(list(live))
                p.xbox_HeapFree(a)
                del live[a]
            rows = [r for r in (p.g_heap_allocations[i] for i in range(p.g_heap_alloc_count)) if r.allocation_size]
            self.assertEqual(p.g_heap_record_count, len(rows))
            self.assertEqual(p.g_heap_free_count, sum(not r.in_use for r in rows))
            self.assertEqual({r.xbox_va: r.allocation_size for r in rows if r.in_use}, live)
            low = sorted((r.xbox_va, r.allocation_size) for r in rows)
            self.assertTrue(all(x + n <= y for (x, n), (y, _) in zip(low, low[1:])))
            # nothing lost: the blocks and the middle are the whole bank
            self.assertEqual(sum(n for _, n in low) + p.xbox_HeapFrontierBytes(), SIZE)
        self.assertGreater(refused, 0)


@unittest.skipUnless(Program, 'needs pycparser')
class MainPool(unittest.TestCase):
    """Lua's way out when the title heap has no room: the game's main heap."""
    def test_borrows_from_an_expanded_heap(self):
        t = (SRC / 'recomp_manual.c').read_text(encoding='utf-8')
        t = t[t.index('typedef struct merc_lua_pool_block {'):t.index('static uint32_t merc_lua_allocate(')]
        t = re.sub(r'extern void \w+\(void\);', '', t).replace('struct merc_lua_pool_block *next', 'uint32_t next')
        t = t[:t.index('static int merc_main_pool_free')].replace('record->next = *blocks;', '')
        context = 'typedef struct recomp_saved_guest_cpu_context { uint32_t eax; } recomp_saved_guest_cpu_context;'
        for blocks, free_end, want in ((7000, 60, 0xABC0), (19 * 1024 + 384, 400, 0xABC0), (40960, 40958, 0), (0, 0, 0)):
            pool = {0: 0x9D0000, 4: MAIN, 8: 10 << 20, 0x14: blocks, 0x18: free_end, 0x1C: max(blocks - 900, 0)}

            def pool_alloc():
                p.g_eax = 0xABC0
            p = Program('static uint32_t g_esp, g_ecx, g_eax;' + context + t, memory=0,
                        guest_u32=lambda a: pool[a - 0x645984], malloc=lambda k: p.ns[k](), recomp_guest_push_u32=lambda v: None,
                        recomp_save_guest_cpu_context=lambda c: None, recomp_restore_guest_cpu_context=lambda c: None,
                        sub_001F6D80=pool_alloc)
            p.g_esp = 0x400000
            self.assertEqual(p.merc_main_pool_allocate(32, [None], 'lua-memory'), want, blocks)


@unittest.skipUnless(Program, 'needs pycparser')
class ScriptLoad(unittest.TestCase):
    """0x1DC520 (a script's load), patched as Patch-Generated.py says."""
    SOURCE, TEXT, NAME, L = 0x500000, 1234, 0x2F0000, 0x600000

    def play(self, results):
        t = next((x for x in (f.read_text(encoding='utf-8') for f in (SRC / 'recomp/gen').glob('recomp_00*.c'))
                  if 'void sub_001DC520(void)\n{' in x), None)
        if t is None:
            self.skipTest('no generated sources here')
        body = t[t.index('void sub_001DC520(void)\n{'):]
        body = re.sub(r'/\*.*?\*/', '', body[:body.index('\n}') + 2], flags=re.S)
        # its one forward goto, as a block
        body, n = re.subn(r'if \(TEST_NZ\(edi, edi\)\) goto loc_001DC566;(.*?)(?=loc_001DC566:)', r'if (edi == 0u) {\1}\n', body, flags=re.S)
        self.assertEqual(n, 1)
        body = re.sub(r'loc_\w+: ;', '', body)
        body = re.sub(r'\b(uint32_t|void|int) recomp_\w+\((uint32_t[ *,]*)+\);', '', body)
        body = re.sub(r'POP32\(esp, (\w+)\);', r'\1 = MEM32(esp); esp = esp + 4u;', body)
        self.assertIn('recomp_lua_load_again', body)
        calls = []

        def g(a):
            return int.from_bytes(p.memory[a:a + 4], 'little')

        def put(a, v):
            p.memory[a:a + 4] = (v & 0xFFFFFFFF).to_bytes(4, 'little')

        def push(_, v):
            p.esp -= 4
            put(p.esp, v)

        def ret():
            p.esp += 4

        def load():                                     # lua_load(L, reader, data, name)
            s = p.esp + 4
            data = g(s + 8)
            calls.append(('load', g(s), g(s + 4), g(data), g(data + 4), g(s + 12)))
            put(data + 4, 0)                            # the reader gives its text once
            for i in range(4):
                put(s + i * 4, 0xDEAD)                  # a callee may use its arguments' places
            p.eax = results.pop(0)
            ret()

        def again(vm, status):
            calls.append(('collect', vm, status))
            return 1

        def call():
            calls.append(('call', g(p.esp + 4)))
            p.eax = 0
            ret()

        # (PUSH32's first argument is esp, unused here)
        p = Program('static uint32_t eax, ecx, edx, esp, esi, edi;' + body, memory=0x700000, MEM32=g, set_MEM32=put, PUSH32=push,
                    RECOMP_TRACE_FUNC=lambda a: None, recomp_shl_vm_checkpoint=lambda *a: None, sub_001DD610=load,
                    sub_001DD5A0=call, sub_001DC4B0=ret, recomp_lua_load_again=again,
                    recomp_prepare_mission_script=lambda s, n, out: 0, recomp_title_heap_free=None,
                    recomp_lua_pcall_checkpoint=lambda vm, status, d: calls.append(('done', vm, status)))
        p.esp, p.esi, p.edi = 0x400000, 11, 22
        for i, v in enumerate((0, self.L, self.SOURCE, self.TEXT, self.NAME)):
            put(p.esp + i * 4, v)
        p.sub_001DC520()
        self.assertEqual((p.esp, p.esi, p.edi), (0x400004, 11, 22))
        return calls, p.eax

    def test_tried_again_after_a_collection(self):
        load = ('load', self.L, 0x1DC460, self.SOURCE, self.TEXT, self.NAME)
        collect, call = ('collect', self.L, 4), ('call', self.L)
        self.assertEqual(self.play([0]), ([load, call, ('done', self.L, 0)], 0))
        self.assertEqual(self.play([4, 0]), ([load, collect, load, call, ('done', self.L, 0)], 0))
        self.assertEqual(self.play([4, 4]), ([load, collect, load, ('done', self.L, 4)], 4))
        self.assertEqual(self.play([3]), ([load, ('done', self.L, 3)], 3))           # a syntax error: once


if __name__ == '__main__':
    unittest.main()
