"""Run src/blame_guest.h's rules, the C source itself, against a made-up world.

The header is parsed with pycparser and translated to Python, so this needs no
compiler and runs where new programs may not (Smart App Control).
    python -m pip install pycparser; python scripts/test_blame.py
"""
from __future__ import annotations

import re
import struct
import unittest
from pathlib import Path

from pycparser import c_ast, c_parser

HEADER = Path(__file__).resolve().parents[1] / "src" / "blame_guest.h"
M = 0xFFFFFFFF
PRE = """
typedef unsigned int uint32_t;
int recomp_guard_guest_span(uint32_t p, uint32_t bytes);
uint32_t guest_u32(uint32_t p);
float guest_f32(uint32_t p);
"""


def f32(v):
    return struct.unpack("<f", struct.pack("<f", v))[0]


class Translate:
    """C (the header's subset) to Python: uint32 wraps, float is single."""

    def __init__(self, ast):
        self.out, self.types, self.globals = [], {}, set()
        for n in ast.ext:
            if isinstance(n, c_ast.Decl):
                if isinstance(n.type, c_ast.FuncDecl):
                    self.types[n.name] = self.ctype(n.type.type)
                elif isinstance(n.type, c_ast.Enum):
                    for e in n.type.values.enumerators:
                        self.types[e.name] = "int"
                        self.out.append(f"{e.name} = {self.ex(e.value)[0]}")
                else:
                    self.globals.add(n.name)
                    self.out.append(f"{n.name} = {self.zero(n.type)}")
                    self.types[n.name] = self.ctype(n.type)
            elif isinstance(n, c_ast.FuncDef):
                self.types[n.decl.name] = self.ctype(n.decl.type.type)
                saved = dict(self.types)
                params = [p for p in (n.decl.type.args.params if n.decl.type.args else []) if p.name]
                for p in params:
                    self.types[p.name] = self.ctype(p.type)
                self.out.append(f"def {n.decl.name}({', '.join(p.name for p in params)}):")
                self.out.append("    global " + ", ".join(sorted(self.globals)))
                self.st(n.body, 1)
                self.types = {**saved}

    def ctype(self, t):
        while not isinstance(t, (c_ast.IdentifierType, c_ast.Enum)):
            t = t.type
        return {"uint32_t": "uint", "int": "int", "float": "float", "void": "void"}[t.names[0]]

    def zero(self, t):
        if isinstance(t, c_ast.ArrayDecl):
            return f"[{self.zero(t.type)} for _ in range({self.ex(t.dim)[0]})]"
        return "0.0" if self.ctype(t) == "float" else "0"

    @staticmethod
    def wrap(s, t):
        return {"uint": f"(int({s}) & 0xFFFFFFFF)", "float": f"f32({s})", "int": f"int({s})"}[t]

    def ex(self, e):
        if isinstance(e, c_ast.Constant):
            v = e.value
            if e.type == "float" or re.search(r"\d\.\d", v):
                return v.rstrip("f"), "float"
            return str(int(v.rstrip("uU"), 0)), "uint" if v[-1] in "uU" else "int"
        if isinstance(e, c_ast.ID):
            return e.name, self.types[e.name]
        if isinstance(e, c_ast.ArrayRef):
            a, t = self.ex(e.name)
            return f"{a}[{self.ex(e.subscript)[0]}]", t
        if isinstance(e, c_ast.FuncCall):
            args = [self.ex(a)[0] for a in (e.args.exprs if e.args else [])]
            return f"{e.name.name}({', '.join(args)})", self.types[e.name.name]
        if isinstance(e, c_ast.Cast):
            t = self.ctype(e.to_type)
            return self.wrap(self.ex(e.expr)[0], t), t
        if isinstance(e, c_ast.UnaryOp):
            s, t = self.ex(e.expr)
            return (f"int(not ({s}))", "int") if e.op == "!" else (f"({e.op}({s}))", t)
        if isinstance(e, c_ast.TernaryOp):
            (a, t), (b, u) = self.ex(e.iftrue), self.ex(e.iffalse)
            return f"(({a}) if ({self.ex(e.cond)[0]}) else ({b}))", "uint" if "uint" in (t, u) else t
        if isinstance(e, c_ast.BinaryOp):
            (a, t), (b, u) = self.ex(e.left), self.ex(e.right)
            if e.op in ("&&", "||"):
                return f"(bool({a}) {'and' if e.op == '&&' else 'or'} bool({b}))", "int"
            if e.op in ("==", "!=", "<", ">", "<=", ">="):
                return f"(({a}) {e.op} ({b}))", "int"
            t = "float" if "float" in (t, u) else "uint" if "uint" in (t, u) else "int"
            return self.wrap(f"({a}) {e.op} ({b})", t), t
        raise NotImplementedError(type(e).__name__)

    def st(self, s, d):
        p = "    " * d
        if isinstance(s, c_ast.Compound):
            for x in s.block_items or []:
                self.st(x, d)
            if not s.block_items:
                self.out.append(p + "pass")
        elif isinstance(s, c_ast.DeclList):
            for x in s.decls:
                self.st(x, d)
        elif isinstance(s, c_ast.Decl):
            self.types[s.name] = self.ctype(s.type)
            self.out.append(p + f"{s.name} = " + self.wrap(self.ex(s.init)[0], self.types[s.name]))
        elif isinstance(s, c_ast.Assignment):
            left, t = self.ex(s.lvalue)
            right = self.ex(s.rvalue)[0]
            self.out.append(p + f"{left} = " + self.wrap(right if s.op == "=" else f"{left} {s.op[:-1]} {right}", t))
        elif isinstance(s, c_ast.UnaryOp) and s.op in ("p++", "p--", "++", "--"):
            left, t = self.ex(s.expr)
            self.out.append(p + f"{left} = " + self.wrap(f"{left} {'+' if '+' in s.op else '-'} 1", t))
        elif isinstance(s, c_ast.If):
            self.out.append(p + f"if {self.ex(s.cond)[0]}:")
            self.st(s.iftrue, d + 1)
            if s.iffalse:
                self.out.append(p + "else:")
                self.st(s.iffalse, d + 1)
        elif isinstance(s, c_ast.For):      # for (T i = 0; i < N; i++), so continue and break are Python's
            i = s.init.decls[0].name
            self.types[i] = "uint"
            assert s.next.op == "p++" and s.cond.op == "<" and s.cond.left.name == i
            self.out.append(p + f"for {i} in range({self.ex(s.init.decls[0].init)[0]}, {self.ex(s.cond.right)[0]}):")
            self.st(s.stmt, d + 1)
        elif isinstance(s, c_ast.Return):
            self.out.append(p + "return" + (f" {self.ex(s.expr)[0]}" if s.expr else ""))
        elif isinstance(s, (c_ast.Break, c_ast.Continue)):
            self.out.append(p + type(s).__name__.lower())
        elif isinstance(s, c_ast.FuncCall):
            self.out.append(p + self.ex(s)[0])
        else:
            raise NotImplementedError(type(s).__name__)


def load():
    src = re.sub(r"/\*.*?\*/", " ", HEADER.read_text(encoding="utf8"), flags=re.S)
    for name, value in re.findall(r"^#define (\w+) (\w+)$", src, re.M):
        src = re.sub(rf"^#define {name} .*$", "", src, flags=re.M)
        src = re.sub(rf"\b{name}\b", value, src)
    return compile("\n".join(Translate(c_parser.CParser().parse(PRE + src)).out), "blame_guest.h", "exec")


CODE = load()
PLAYER_VT, OTHER_VT = 0x2E32B8, 0x2E2CE0
US, THEM, CIV = 2, 8, 128


class World:
    def __init__(self):
        self.mem, self.now, self.next = {}, 1_000_000, 0x1000000
        self.c = {"f32": f32, "recomp_guard_guest_span": lambda p, n: int(0x10000 <= p < 0x4000000),
                  "guest_u32": lambda p: self.mem.get(p, 0) & M,
                  "guest_f32": lambda p: struct.unpack("<f", struct.pack("<I", self.mem.get(p, 0) & M))[0]}
        exec(CODE, self.c)
        self.player = self.actor(0, 0, US, PLAYER_VT)

    def put(self, p, x, z):
        for off, v in ((0xE0, x), (0xE8, z)):
            self.mem[p + off] = struct.unpack("<I", struct.pack("<f", v))[0]

    def actor(self, x, z, side=THEM, vt=OTHER_VT, at=None):
        p = at or self.next
        if not at:
            self.next += 0x2000
        self.mem.update({p: vt, p + 8: p + 0x1000, p + 0x1028: self.next ^ 0x5A5A0000 ^ self.now, p + 0xF4: side})
        self.mem[p + 0x98] = struct.unpack("<I", struct.pack("<f", 100.0))[0]
        self.put(p, x, z)
        return p

    def fire(self, shooter, is_player=0, x=0, z=0):
        ammo = self.actor(x, z)
        self.c["blame_fired"](ammo, shooter, is_player, self.now)
        return ammo

    def enter(self, obj, fn=0x219E0, chain=0):
        self.c["blame_enter"](obj, fn, chain, self.now)

    def leave(self):
        self.c["blame_leave"]()

    def blast(self, x, z):
        self.c["blame_blast"](f32(x), f32(z), self.now)

    def blast_end(self):
        self.c["g_blame_blasts"] -= 1

    def hit(self, victim, guess=None, attacker=0):
        """Damage as TakeDamage sees it: who is charged when the guess is the player."""
        self.c["blame_hurt"](victim, attacker, self.now)
        return self.c["blame_judge"](victim, guess or self.player, self.now)

    def shot(self, ammo, victim, x=None, z=None):
        self.enter(ammo)
        if x is not None:
            self.blast(x, z)
        out = self.hit(victim)
        if x is not None:
            self.blast_end()
        self.leave()
        return out

    def why(self):
        return self.c["g_blame_why"]


class Blame(unittest.TestCase):
    def setUp(self):
        self.w = World()
        self.p = self.w.player

    def test_his_own_fire_is_still_his(self):
        w = self.w
        v = w.actor(80, 0)
        self.assertEqual(w.shot(w.fire(self.p, 1), v), self.p)                    # a bullet
        self.assertEqual(w.shot(w.fire(self.p, 1), v, 80, 0), self.p)             # an RPG, a grenade
        car = w.actor(0, 0, 0)
        self.assertEqual(w.shot(w.fire(car, 1), v, 80, 0), self.p)                # his vehicle's gun

    def test_c4_after_a_long_fight(self):
        w = self.w
        c4 = w.fire(self.p, 1)
        npc = w.actor(50, 0)
        for i in range(20000):
            w.fire(npc)
            w.now += 20
        w.enter(c4, 0x17A20)
        w.blast(90, 0)
        self.assertEqual(w.hit(w.actor(90, 5)), self.p)

    def test_others_fire_is_theirs(self):
        w = self.w
        soldier, civ = w.actor(60, 0, THEM), w.actor(70, 0, CIV)
        self.assertEqual(w.shot(w.fire(soldier), civ), soldier)
        self.assertEqual(w.shot(w.fire(soldier), civ, 70, 0), soldier)
        self.assertEqual(w.shot(w.fire(soldier), w.actor(61, 0, THEM)), 0)        # his own side: no feud
        ammo = w.fire(soldier)
        w.mem[soldier + 0x98] = 0                                                # dead before it landed
        self.assertEqual(w.shot(ammo, civ, 70, 0), 0)
        self.assertEqual(w.shot(ammo, civ, 70, 0), 0)

    def test_firer_gone_and_his_place_taken(self):
        w = self.w
        soldier = w.actor(60, 0, THEM)
        ammo = w.fire(soldier)
        w.now += 5000
        w.actor(60, 0, THEM, at=soldier)                                         # another actor at that address
        self.assertEqual(w.shot(ammo, w.actor(70, 0, CIV)), 0)

    def test_others_beside_his_blast_stay_theirs(self):
        w = self.w
        w.shot(w.fire(self.p, 1), w.actor(70, 0), 70, 0)
        soldier = w.actor(60, 0, THEM)
        self.assertEqual(w.shot(w.fire(soldier), w.actor(72, 0, CIV), 72, 0), soldier)

    def test_unknown_blast(self):
        w = self.w
        v = w.actor(80, 0)
        w.blast(80, 0)
        self.assertEqual(w.hit(v), 0)                                            # he sat still
        w.blast_end()
        w.shot(w.fire(self.p, 1), w.actor(90, 0), 90, 0)
        w.blast(80, 0)
        self.assertEqual(w.hit(v), self.p)                                       # his blast 10 m off just now
        w.now += 21000
        self.assertEqual(w.hit(v), 0)                                            # long ago
        w.blast_end()

    def test_unknown_blast_at_his_feet(self):
        w = self.w
        w.blast(5, 0)
        self.assertEqual(w.hit(w.actor(5, 0)), 0)

    def test_chain(self):
        w = self.w
        jeep, v = w.actor(80, 0, 0), w.actor(85, 0, CIV)
        w.shot(w.fire(self.p, 1), jeep, 80, 0)
        w.now += 60000                                                           # it burns, then goes
        w.enter(jeep, 0x24B80, 1)
        w.blast(80, 0)
        self.assertEqual(w.hit(v), self.p)
        w.blast_end()
        w.leave()
        soldier = w.actor(60, 0, THEM)
        w.shot(w.fire(soldier), jeep)
        w.enter(jeep, 0x24B80, 1)
        w.now += 30000
        w.blast(80, 0)
        self.assertEqual(w.hit(v), soldier)
        w.blast_end()
        w.leave()
        w.now += 130000
        w.enter(jeep, 0x24B80, 1)
        w.blast(80, 0)
        self.assertEqual(w.hit(v), 0)

    def test_chain_inside_a_hit_inherits(self):
        w = self.w
        w.enter(w.fire(self.p, 1))
        w.enter(w.actor(80, 0, 0), 0x36670, 1)
        self.assertEqual(w.hit(w.actor(81, 0)), self.p)
        w.leave()
        w.leave()
        self.assertEqual((w.c["g_blame_kind"], w.c["g_blame_depth"], w.c["g_blame_fn"]), (0, 0, 0))

    def test_called_support(self):
        w = self.w
        marker = w.fire(self.p, 1, 200, 0)
        w.enter(marker, 0x1CF90)
        plane = w.actor(600, 0, US)
        w.c["blame_spawned"](plane, w.now)
        w.leave()
        w.now += 40000
        v = w.actor(205, 0)
        self.assertEqual(w.shot(w.fire(plane), v, 205, 0), self.p)
        w.blast(230, 0)                                                          # its crash, by a script
        self.assertEqual(w.hit(v), self.p)
        w.blast_end()
        # a mission's own strike: its marker came from a script
        w.enter(w.actor(900, 0), 0x1CF90)
        other = w.actor(900, 0, US)
        w.c["blame_spawned"](other, w.now)
        w.leave()
        self.assertEqual(w.shot(w.fire(other), w.actor(900, 5), 900, 0), other)

    def test_bomblets(self):
        w = self.w
        w.enter(w.fire(self.p, 1, 80, 0))
        bomblet = w.actor(80, 0)
        w.c["blame_spawned"](bomblet, w.now)
        w.leave()
        self.assertEqual(w.shot(bomblet, w.actor(82, 0), 82, 0), self.p)

    def test_no_shot(self):
        w = self.w
        self.assertEqual(w.hit(w.actor(5, 0)), self.p)                           # run over
        self.assertEqual(w.hit(w.actor(80, 0)), 0)                               # someone else's car, far off
        v = w.actor(80, 0)
        w.shot(w.fire(self.p, 1), v)
        w.now += 3000
        self.assertEqual(w.hit(v), self.p)                                       # shot, then fell
        w.now += 20000
        self.assertEqual(w.hit(v), 0)

    def test_deep_nesting_comes_back(self):
        w = self.w
        for _ in range(100):
            w.enter(w.fire(self.p, 1))
        for _ in range(101):
            w.leave()
        self.assertEqual((w.c["g_blame_kind"], w.c["g_blame_depth"]), (0, 0))


if __name__ == "__main__":
    unittest.main()
