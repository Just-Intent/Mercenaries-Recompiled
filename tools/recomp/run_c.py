"""Run plain C from the port's sources in Python, for tests without a compiler.

A subset: 32- and 64-bit unsigned and int arithmetic (wrapped as C does),
structs and arrays of them, loops, calls; no goto, unions or casts between
struct types. A struct pointer is the Python object, an array a list, and a
guest address an int into `memory`. Needs pycparser.
"""
import re

from pycparser import c_ast, c_parser

TYPES = {'uint32_t': 'u32', 'uint16_t': 'u16', 'uint8_t': 'u8', 'uint64_t': 'u64', 'size_t': 'u64', 'uintptr_t': 'u64',
         'int': 'i32', 'int32_t': 'i32', 'void': 'void', 'char': 'i32', 'SRWLOCK': 'i32'}
MASK = {'u8': 0xFF, 'u16': 0xFFFF, 'u32': 0xFFFFFFFF, 'u64': (1 << 64) - 1}
NUMBERS = (*MASK, 'i32')


def wrap_i32(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v & 0x80000000 else v


class LazyList:
    """calloc'ed or static structs, each made when first looked at."""
    def __init__(self, n, make):
        self.n, self.make, self.items = n, make, {}

    def __getitem__(self, i):
        assert 0 <= i < self.n, (i, self.n)
        if i not in self.items:
            self.items[i] = self.make()
        return self.items[i]


def preprocess(text, defines=None):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text).replace('\\\n', ' ')
    macros, out = {}, []
    for line in text.split('\n'):
        m = re.match(r'\s*#\s*define\s+(\w+)\s+(.+)', line)
        if m:
            macros[m.group(1)] = m.group(2).strip()
        elif not re.match(r'\s*#', line):
            out.append(line)
    macros.update(defines or {})
    text = '\n'.join(out)
    for _ in range(8):
        text = re.sub(r'"(?:\\.|[^"\\])*"|\b[A-Za-z_]\w*\b', lambda m: macros.get(m.group(0), m.group(0)), text)
    return text


class Translate:
    def __init__(self, text, defines=None):
        names = ' '.join(f'typedef int {n};' for n in TYPES if n not in ('int', 'void', 'char'))
        ast = c_parser.CParser().parse(names + preprocess(text, defines))
        self.structs, self.globals, self.functions, self.locals, self.lines, self.n = {}, {}, {}, {}, [], 0
        for d in ast.ext:
            if isinstance(d, c_ast.FuncDef):
                self.functions[d.decl.name] = self.type(d.decl.type.type)
            elif isinstance(d, c_ast.Decl) and d.name and not isinstance(d.type, c_ast.FuncDecl):
                self.globals[d.name] = self.type(d.type)
        for d in ast.ext:
            self.top(d)

    def emit(self, depth, s):
        self.lines.append('    ' * depth + s)

    def type(self, t):
        while isinstance(t, c_ast.TypeDecl):
            t = t.type
        if isinstance(t, c_ast.PtrDecl):
            return 'ptr:' + self.type(t.type)
        if isinstance(t, c_ast.ArrayDecl):
            return 'arr:' + self.type(t.type)
        if isinstance(t, c_ast.Struct):
            return 'struct:' + t.name
        return TYPES.get(t.names[-1]) or ('i32' if t.names[-1] in ('unsigned', 'long') else 'struct:' + t.names[-1])

    def fresh(self, t):
        """The Python for a zeroed object of a declared type."""
        if isinstance(t, c_ast.ArrayDecl):
            n, inner = self.ex(t.dim)[0], self.type(t.type)
            if inner.startswith('struct:'):
                return f'LazyList({n}, {inner[7:]})'
            return f'[{"None" if inner.startswith("ptr:") else 0}] * ({n})'
        k = self.type(t)
        return 'None' if k.startswith('ptr:') else f'{k[7:]}()' if k.startswith('struct:') else '0'

    def top(self, d):
        if isinstance(d, c_ast.Typedef):
            s = d.type.type if isinstance(d.type, c_ast.TypeDecl) else None
            if isinstance(s, c_ast.Struct) and s.decls:
                self.structs[d.name] = {f.name: self.type(f.type) for f in s.decls}
                self.emit(0, f'class {d.name}:')
                self.emit(1, 'def __init__(self):')
                for f in s.decls:
                    self.emit(2, f'self.{f.name} = {self.fresh(f.type)}')
        elif isinstance(d, c_ast.FuncDef):
            self.function(d)
        elif isinstance(d, c_ast.Decl) and isinstance(d.type, c_ast.Enum):
            at = 0
            for e in d.type.values.enumerators:
                at = int(e.value.value, 0) if e.value else at
                self.globals[e.name] = 'i32'
                self.emit(0, f'{e.name} = {at}')
                at += 1
        elif isinstance(d, c_ast.Decl) and d.name and not isinstance(d.type, c_ast.FuncDecl):
            self.emit(0, f'{d.name} = {self.ex(d.init)[0] if d.init else self.fresh(d.type)}')

    def function(self, d):
        self.locals = {}
        args = []
        for p in (d.decl.type.args.params if d.decl.type.args else []):
            if isinstance(p, c_ast.Decl):
                args.append(p.name)
                self.locals[p.name] = self.type(p.type)
        self.returns = self.functions[d.decl.name]
        self.emit(0, f'def {d.decl.name}({", ".join(args)}):')
        if self.globals:
            self.emit(1, 'global ' + ', '.join(sorted(self.globals)))
        self.block(d.body, 1)

    def block(self, b, depth):
        for s in (b.block_items or []) if isinstance(b, c_ast.Compound) else [b] if b else []:
            self.statement(s, depth)
        self.emit(depth, 'pass')

    def assign(self, depth, target, kind, value, have):
        value = self.to(value, have, kind)
        m = re.match(r'(MEM\d+)\((.*)\)$', target, re.S)
        self.emit(depth, f'set_{m.group(1)}({m.group(2)}, {value})' if m else f'{target} = {value}')

    def statement(self, s, depth):
        e = lambda x: self.ex(x)[0]
        if isinstance(s, c_ast.Compound):
            self.block(s, depth)
        elif isinstance(s, c_ast.DeclList):
            for d in s.decls:
                self.statement(d, depth)
        elif isinstance(s, c_ast.Decl):
            self.locals[s.name] = k = self.type(s.type)
            if s.init is None or isinstance(s.init, c_ast.InitList):
                self.emit(depth, f'{s.name} = {self.fresh(s.type)}')
            else:
                self.assign(depth, s.name, k, *self.ex(s.init))
        elif isinstance(s, c_ast.If):
            self.emit(depth, f'if {e(s.cond)}:')
            self.block(s.iftrue, depth + 1)
            if s.iffalse:
                self.emit(depth, 'else:')
                self.block(s.iffalse, depth + 1)
        elif isinstance(s, c_ast.While):
            self.emit(depth, f'while {e(s.cond)}:')
            self.block(s.stmt, depth + 1)
        elif isinstance(s, (c_ast.For, c_ast.DoWhile)):
            self.n += 1
            again = f'_again{self.n}'
            if isinstance(s, c_ast.For) and s.init:
                self.statement(s.init, depth)
            self.emit(depth, f'{again} = False')
            self.emit(depth, 'while True:')
            if isinstance(s, c_ast.For):
                self.emit(depth + 1, f'if {again}:')
                self.block(s.next, depth + 2)
                self.emit(depth + 1, f'{again} = True')
                if s.cond:
                    self.emit(depth + 1, f'if not ({e(s.cond)}): break')
            else:
                self.emit(depth + 1, f'if {again} and not ({e(s.cond)}): break')
                self.emit(depth + 1, f'{again} = True')
            self.block(s.stmt, depth + 1)
        elif isinstance(s, c_ast.Assignment):
            if isinstance(s.rvalue, c_ast.UnaryOp) and s.rvalue.op in ('p++', 'p--'):   # a = b++;
                self.statement(c_ast.Assignment(s.op, s.lvalue, s.rvalue.expr), depth)
                return self.statement(s.rvalue, depth)
            target, k = self.ex(s.lvalue)
            value, have = self.ex(s.rvalue)
            if s.op != '=':
                value, have = self.binary(s.op[:-1], target, k, value, have)
            self.assign(depth, target, k, value, have)
        elif isinstance(s, c_ast.UnaryOp) and s.op.strip('p') in ('++', '--'):
            target, k = self.ex(s.expr)
            self.assign(depth, target, k, *self.binary(s.op.strip('p')[0], target, k, '1', 'i32'))
        elif isinstance(s, c_ast.Return):
            self.emit(depth, 'return ' + (self.to(*self.ex(s.expr), self.returns) if s.expr else ''))
        elif isinstance(s, c_ast.Break):
            self.emit(depth, 'break')
        elif isinstance(s, c_ast.Continue):
            self.emit(depth, 'continue')
        elif not isinstance(s, c_ast.EmptyStatement):
            self.emit(depth, e(s))

    @staticmethod
    def to(code, have, want):
        if want in MASK and have != want:
            return f'(({code}) & {MASK[want]})'
        return f'wrap_i32({code})' if want == 'i32' and have in ('u32', 'u64') else code

    @staticmethod
    def common(a, b):
        return 'u64' if 'u64' in (a, b) else 'u32' if 'u32' in (a, b) else 'i32'

    def binary(self, op, a, ka, b, kb):
        if op in ('&&', '||'):
            return f'(1 if ({a}) {"and" if op == "&&" else "or"} ({b}) else 0)', 'i32'
        number = ka in NUMBERS and kb in NUMBERS
        if op in ('==', '!=', '<', '>', '<=', '>='):
            if number:
                k = self.common(ka, kb)
                a, b = self.to(a, ka, k), self.to(b, kb, k)
                return f'(1 if ({a}) {op} ({b}) else 0)', 'i32'
            assert op in ('==', '!='), (op, a, b)
            return f'(1 if ({a}) {"is" if op == "==" else "is not"} ({b}) else 0)', 'i32'
        assert number, (op, a, ka, b, kb)
        k = self.common(ka, 'i32' if op in ('<<', '>>') else kb)
        if op not in ('<<', '>>'):
            a, b = self.to(a, ka, k), self.to(b, kb, k)
        code = f'(({a}) {"//" if op == "/" else op} ({b}))'
        return (f'({code} & {MASK[k]})' if k in MASK and op in ('+', '-', '*', '<<') else code), k

    def ex(self, x):
        if isinstance(x, c_ast.Constant):
            if x.type == 'string':
                return x.value, 'ptr:i32'
            if x.type == 'char':
                return f'ord({x.value})', 'i32'
            v = int(x.value.rstrip('uUlL'), 0)
            return str(v), 'u32' if x.value[-1] in 'uU' or v > 0x7FFFFFFF else 'i32'
        if isinstance(x, c_ast.ID):
            if x.name == 'NULL':
                return 'None', 'ptr:void'
            return x.name, self.locals.get(x.name) or self.globals.get(x.name) or 'u32'
        if isinstance(x, c_ast.StructRef):
            o, k = self.ex(x.name)
            return f'{o}.{x.field.name}', self.structs[k.split('struct:')[1]][x.field.name]
        if isinstance(x, c_ast.ArrayRef):
            o, k = self.ex(x.name)
            return f'{o}[{self.ex(x.subscript)[0]}]', k.split(':', 1)[1]
        if isinstance(x, c_ast.UnaryOp):
            if x.op == 'sizeof':
                k = self.type(x.expr.type) if isinstance(x.expr, c_ast.Typename) else self.ex(x.expr)[1]
                return f'sizeof({k.split("struct:")[-1]!r})', 'ptr:void'
            o, k = self.ex(x.expr)
            if x.op == '&':
                return o, 'ptr:' + k
            if x.op == '*':
                return (o if k.startswith('ptr:struct') else f'{o}[0]'), k[4:]
            if x.op == '!':
                return f'(0 if ({o}) else 1)', 'i32'
            if x.op in ('-', '~'):
                k = self.common(k, 'i32')
                return (f'(({x.op}({o})) & {MASK[k]})' if k in MASK else f'({x.op}({o}))'), k
            raise NotImplementedError(x.op)
        if isinstance(x, c_ast.BinaryOp):
            return self.binary(x.op, *self.ex(x.left), *self.ex(x.right))
        if isinstance(x, c_ast.TernaryOp):
            (a, ka), (b, kb) = self.ex(x.iftrue), self.ex(x.iffalse)
            k = self.common(ka, kb) if ka in NUMBERS and kb in NUMBERS else ka
            return f'(({a}) if ({self.ex(x.cond)[0]}) else ({b}))', k
        if isinstance(x, c_ast.Cast):
            o, k = self.ex(x.expr)
            want = self.type(x.to_type.type)
            return (self.to(o, k, want) if k in NUMBERS and want in NUMBERS else o), want
        if isinstance(x, c_ast.FuncCall):
            args = [self.ex(a)[0] for a in (x.args.exprs if x.args else [])]
            return f'{x.name.name}({", ".join(args)})', self.functions.get(x.name.name, 'u32')
        raise NotImplementedError(type(x))


class Program:
    """The translated source with a guest memory; its names are attributes."""
    def __init__(self, text, memory=0x04000000, defines=None, **given):
        ns = dict(
            LazyList=LazyList, wrap_i32=wrap_i32, sizeof=lambda n: n, stderr=None,
            fprintf=lambda *a: 0, fflush=lambda *a: 0, guest_ptr=lambda a: a, free=lambda p: None,
            calloc=self._calloc, realloc=lambda p, n: (p or []) + [None] * (n - len(p or [])),
            memset=self._memset, memcpy=self._memcpy, snprintf=self._snprintf,
            xbox_preview_log_event=self._log, xbox_preview_log_sample=self._log,
            **{f'{w}SRWLock{k}': lambda x: None for w in ('Acquire', 'Release') for k in ('Exclusive', 'Shared')})
        ns.update(given)
        self.__dict__.update(memory=bytearray(memory), logs=[], ns=ns,
                             python='\n'.join(Translate(text, defines).lines))
        exec(compile(self.python, '<c>', 'exec'), ns)

    def __getattr__(self, n):
        if n.startswith('__'):
            raise AttributeError(n)
        return self.ns[n]

    def __setattr__(self, n, v):
        assert n in self.ns, n
        self.ns[n] = v

    def _log(self, category, f, *a):
        self.logs.append(f.replace('%llu', '%u') % a)

    def _calloc(self, n, kind):
        return self.ns[kind]() if n == 1 else LazyList(n, self.ns[kind])

    def _memset(self, p, v, n):
        if isinstance(p, int):
            assert p + n <= len(self.memory)
            self.memory[p:p + n] = bytes([v]) * n
        elif isinstance(p, LazyList):
            p.items.clear()
        else:
            p[:] = [0] * len(p)

    def _memcpy(self, to, at, n):
        self.memory[to:to + n] = self.memory[at:at + n]

    @staticmethod
    def _snprintf(to, n, f, *a):
        to[0] = f % a
