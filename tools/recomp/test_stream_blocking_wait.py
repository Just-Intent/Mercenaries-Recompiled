"""Play a blocking level-file wait on the production streaming functions.

No compiler needed: the translated C of the streaming manager is run by a small
interpreter. The case is the captured freeze of 2026-12-19: finished buffers
fill the 500 KB budget, five reads wait for room and the disk is idle when a
script reads a level file. The wait (0x218DE0) never returns to the frame loop,
which is all that releases those buffers.
"""
from pathlib import Path
import re, struct

ROOT = Path(__file__).resolve().parents[2]
GEN = ROOT / 'ports/mercenaries/src/recomp/gen'
REAL = ('00218DE0', '00222A10', '00218230', '00222190', '00221D00', '00221D30', '00221DD0', '00221F00',
        '002228C0', '00222310', '002220D0', '00222480', '00222390', '00222290', '00222130', '00221F90', '00222B20',
        '002229C0')
M, ARCHIVE, STACK, RET = 0x417600, 0x420000, 0x8BF000, 0
U = 0xFFFFFFFF


def s32(v):
    v &= U
    return v - (1 << 32) if v & 0x80000000 else v


def sources():
    text = {}
    for f in sorted(GEN.glob('recomp_00*.c')):
        t = f.read_text(encoding='utf-8')
        for a in REAL:
            # (_body: a function plugins can hook)
            i = max(t.find(f'void sub_{a}{end}(void)\n{{') for end in ('', '_body'))
            if i >= 0:
                text[a] = t[i:t.index('\n}', i)]
    assert set(text) == set(REAL), set(REAL) - set(text)
    return text


def compile_body(body):
    """{label: [python statements]} and the labels' order."""
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    body = body[body.index('\nloc_'):]
    blocks, order, now = {}, [], None
    for raw in re.sub(r'&&\s*\n\s*', '&& ', body).split('\n'):
        line = raw.strip()
        m = re.match(r'(loc_\w+): ;$', line)
        if m:
            now = m.group(1)
            order.append(now)
            blocks[now] = []
            continue
        if line:
            blocks[now].append(line)
    return blocks, order


def expr(e):
    m = re.match(r'\((.*)\) \? 1 : 0$', e)
    e = m.group(1) if m else e
    e = re.sub(r'\(u?int(8|32)_t\)', lambda m: 'u8' if m.group(1) == '8' else 'u32' if m.group(0)[1] == 'u' else 's32', e)
    e = re.sub(r'\b(u8|u32|s32)(e[a-z][a-z]|0x\w+)\b', r'\1(\2)', e)
    e = e.replace('&&', ' and ').replace('||', ' or ')
    e = re.sub(r'!(?!=)', ' not ', e)
    e = re.sub(r'\b(0x[0-9A-Fa-f]+|\d+)u\b', r'\1', e)
    return re.sub(r'\b(eax|ebx|ecx|edx|esi|edi|ebp|esp|_flags)\b', r'r["\1"]', e)


class Machine:
    def __init__(self, code, blocking):
        self.code, self.blocking = code, blocking
        self.mem = bytearray(0x900000)
        self.r = dict.fromkeys('eax ebx ecx edx esi edi ebp esp _flags'.split(), 0)
        self.r['esp'] = STACK
        self.reads, self.disk, self.waiting, self.heap = [], None, False, 0x500000
        self.turns, self.used_high = 0, 0
        w = self.w
        self.env = dict(
            r=self.r, u8=lambda v: v & 255, u32=lambda v: v & U, s32=s32, LO8=lambda v: v & 255, MEM32=self.g, MEM8=lambda a: self.mem[a & U],
            TEST_Z=lambda a, b: (a & b & U) == 0, TEST_NZ=lambda a, b: (a & b & U) != 0, TEST_S=lambda a, b: s32(a & b) < 0,
            CMP_EQ=lambda a, b: (a ^ b) & U == 0, CMP_NE=lambda a, b: (a ^ b) & U != 0,
            CMP_G=lambda a, b: s32(a) > s32(b), CMP_GE=lambda a, b: s32(a) >= s32(b), CMP_L=lambda a, b: s32(a) < s32(b),
            CMP_LE=lambda a, b: s32(a) <= s32(b), CMP_BE=lambda a, b: a & U <= b & U,
            recomp_stream_admit_idle=self.admit, recomp_dev_region_import_active=lambda: 0)
        self.memo = {}

    def g(self, a):
        return struct.unpack_from('<I', self.mem, a & U)[0]

    def w(self, a, v):
        struct.pack_into('<I', self.mem, a & U, v & U)

    def push(self, v):
        self.r['esp'] -= 4
        self.w(self.r['esp'], v)

    def ev(self, e):
        if e not in self.memo:
            self.memo[e] = compile(expr(e).strip(), e, 'eval')
        return int(eval(self.memo[e], self.env))

    def admit(self, m, size):
        """stream_admission.h's two rules, read from the header's own numbers."""
        h = (ROOT / 'ports/mercenaries/src/stream_admission.h').read_text()
        budget, limit = (eval(re.search(rf'{n}=([0-9u*]+)', h).group(1).replace('u', '')) for n in ('budget', 'limit'))
        used, idle = self.g(m + 0x3B4), not self.g(m + 0x218) and not self.mem[m + 0x10C] and self.g(m + 0x110) == self.g(m + 0x114)
        if idle and used < budget:
            return 1
        return int(bool(self.blocking and self.waiting and idle and used + size <= limit))

    def call(self, a, *args, this=None):
        if this is not None:
            self.r['ecx'] = this
        for v in reversed(args):
            self.push(v)
        self.push(RET)
        self.run(a)
        return self.r['eax']

    def run(self, a):
        r = self.r
        if a == '002292D1':                         # KeDelayExecutionThread: the disk finishes its read here
            r['esp'] += 4 + 8
            if self.disk:
                self.disk = None
                self.push(M); self.push(0); self.push(0)    # (result 0, bytes, overlapped)
                self.push(RET)
                self.run('00221F00')
            return
        if a == '0022A1E8':                         # ReadFileEx
            self.disk = (self.g(r['esp'] + 4), self.g(r['esp'] + 12))
            self.reads.append(self.disk)
            r['esp'] += 4 + 20
            r['eax'] = 1
            return
        if a == '0023792F':                         # a constructor over an array; here only the lists matter
            r['esp'] += 4 + 20
            return
        blocks, order = self.code[a]
        i = 0
        while True:
            jump = None
            for line in blocks[order[i]]:
                out = self.step(line)
                if out == 'ret':
                    return
                if out:
                    jump = out
                    break
            i = order.index(jump) if jump else i + 1

    def step(self, line):
        r = self.r
        if line.startswith(('(void)0', 'int ', '{', '}', ';')):
            return
        m = re.match(r'if \((.*)\) goto (\w+);$', line)
        if m:
            return m.group(2) if self.ev(m.group(1)) else None
        m = re.match(r'goto (\w+);$', line)
        if m:
            return m.group(1)
        if 'return;' in line:
            tail = re.search(r'sub_(\w+)\(\); return;', line)
            if tail:                                # a jump into it: it returns for both
                self.run(tail.group(1))
            else:
                r['esp'] += int(re.search(r'esp \+= (\d+)', line).group(1))
            return 'ret'
        if line.startswith('recomp_stream_wait_spin'):
            self.waiting = True
            self.turns += 1
            self.used_high = max(self.used_high, self.g(M + 0x3B4))
            if self.turns > 2000:
                raise TimeoutError
            return
        if line.startswith('recomp_stream_wait_end'):
            self.waiting = False
            return
        m = re.match(r'if \((.*)\) (\w+) = (.*);$', line)
        if m:
            if self.ev(m.group(1)):
                r[m.group(2)] = self.ev(m.group(3)) & U
            return
        for part in [p.strip() for p in line.split(';') if p.strip()]:
            m = re.match(r'sub_(\w+)\(\)$', part)
            if m:
                self.run(m.group(1))
                continue
            m = re.match(r'RECOMP_ICALL_SAFE\((.*), _icall_esp\)$', part)
            if m:
                fn = self.ev(m.group(1))
                if fn == 0x179390:                  # the manager's own allocate: argument 1, the size
                    r['eax'] = self.heap
                    self.heap += 0x1000
                r['esp'] += 4
                continue
            m = re.match(r'PUSH32\(esp, (.*)\)$', part)
            if m:
                self.push(self.ev(m.group(1)))
                continue
            m = re.match(r'POP32\(esp, (\w+)\)$', part)
            if m:
                r[m.group(1)] = self.g(r['esp'])
                r['esp'] += 4
                continue
            m = re.match(r'SET_LO8\((\w+), (.*)\)$', part)
            if m:
                r[m.group(1)] = (r[m.group(1)] & ~255 & U) | (self.ev(m.group(2)) & 255)
                continue
            m = re.match(r'MEM8\(([^=]*)\) = (.*)$', part)
            if m:
                self.mem[self.ev(m.group(1))] = self.ev(m.group(2)) & 255
                continue
            m = re.match(r'MEM32\((.*?)\) = (.*)$', part)
            if m:
                self.w(self.ev(m.group(1)), self.ev(m.group(2)))
                continue
            m = re.match(r'(\w+)(\+\+|--)$', part)
            if m:
                r[m.group(1)] = (r[m.group(1)] + (1 if m.group(2) == '++' else -1)) & U
                continue
            m = re.match(r'(e\w\w|_flags|uint32_t _icall_esp) (\+|\|)?= (.*)$', part)
            if m:
                if not m.group(1).startswith('uint32_t'):
                    v = self.ev(m.group(3))
                    r[m.group(1)] = (r[m.group(1)] + v if m.group(2) else v) & U
                continue
            raise NotImplementedError(line)

    # ------------------------------------------------------------ the case
    def setup(self):
        self.w(0x85BF18, M)
        self.call('00222B20', this=M)
        self.w(M + 0x3C0, 0x179390)
        self.w(M + 0x3C4, 0x1793C0)
        a = ARCHIVE                                 # 0x222250, the constructor's own values
        self.w(a + 4, 0); self.w(a + 8, U); self.w(a + 0xC, 0)
        for l in (a + 0x10, a + 0x20):
            self.w(l, l); self.w(l + 4, l); self.w(l + 8, 0); self.w(l + 0xC, 0)
        self.w(a, 1)
        self.w(M + 0x23C, M + 0xE308); self.w(M + 0xE308, a); self.w(M + 0x244, 1)

    def ask(self, sector, size):
        """A request for a file's bytes, and its read queued for room."""
        q = self.call('00222390', sector << 11, size - 2048, 0, 0, this=ARCHIVE)
        read = self.call('00222290', sector << 11, size - 2048, this=ARCHIVE)
        self.push(read); self.push(RET)
        self.r['ecx'] = M
        self.run('00221D30')
        return q

    def frame(self):
        self.call('00218230')
        self.call('00222A10', this=M)


def play(code, blocking):
    g = Machine(code, blocking)
    g.setup()
    kept = [g.ask(100, 147456)]
    for _ in range(4):
        g.frame()
    kept.append(g.ask(300, 376832))                 # let in by the idle rule: the budget is now full
    for _ in range(4):
        g.frame()
    assert g.g(M + 0x3B4) == 524288 and not g.g(M + 0x218), g.g(M + 0x3B4)
    assert all(g.g(q + 0x20) == 2 for q in kept)    # both finished, neither used yet
    for i in range(4):
        g.ask(1000 + 100 * i, 40960)
    wave = g.ask(2000, 65536)                       # the level file
    g.call('00218230')
    assert (g.g(M + 8) - g.g(M + 4)) & 63 == 5      # stream_pending=5, as logged
    thing = 0x480000
    g.w(thing + 0x14, wave)
    before = g.r['esp']
    try:
        g.call('00218DE0', this=thing)
    except TimeoutError:
        return g, False
    assert (g.g(wave + 0x20), g.g(thing + 0x18), g.r['esp']) == (2, 2, before)
    # the frame loop is back: each uses its read, and every buffer is given back
    used = g.g(M + 0x3B4)
    for q in kept + [wave]:
        g.call('002229C0', this=q)
    assert g.g(M + 0x3B4) == used - 524288 - 65536
    return g, True


def main():
    code = {a: compile_body(b) for a, b in sources().items()}
    g, done = play(code, False)
    assert not done, 'the freeze did not happen without the blocking rule'
    assert g.g(M + 0x3B4) == 524288 and len(g.reads) == 2
    g, done = play(code, True)
    assert done and len(g.reads) == 7, (done, len(g.reads))
    print(f'PASS: the captured wait never ends without the blocking rule, and ends in {g.turns} turns with it '
          f'({len(g.reads)} reads, {g.used_high} bytes at most)')


if __name__ == '__main__':
    main()
