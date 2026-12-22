from dataclasses import dataclass
from functools import lru_cache
from itertools import product
import operator
from pathlib import Path
import re

from vk_skip_flow import GUARDS, TOKEN, integer_literal, pairs, split, tokens, unwrap


DIRECTIVE = re.compile(r'^\s*#\s*(\w+)\s*(.*)', re.S)
DEFINE = re.compile(r'(\w+)(?:\(([^()]*)\))?\s*(.*)', re.S)
LOCAL_INCLUDE = re.compile(r'^(?:"([^"\n]+)"|<([^>\n]+)>)$')
VOID_DECL = re.compile(r'\bvoid\s+([a-zA-Z_]\w*)\s*\(')
HOSTS = (
    {'__linux__', '__x86_64__', '__GLIBC__'},
    {'__linux__', '__aarch64__', '__GLIBC__'},
    {'__linux__', '__aarch64__', '__ANDROID__'},
    {'__APPLE__', '__aarch64__'},
    {'__APPLE__', '__aarch64__', 'TARGET_OS_IPHONE'},
    {'_WIN32', '__x86_64__'},
    {'_WIN32', '__aarch64__'},
)
CPP_LIMITS = {'UINTPTR_MAX': (1 << 64) - 1, 'UINT64_MAX': (1 << 64) - 1,
              'UINT32_MAX': (1 << 32) - 1, '__SIZEOF_POINTER__': 8, '__STDC_VERSION__': 201112}



RUNNER_MACROS = GUARDS | {'TEST', 'CHECK', 'CHECK_EQ', 'T_CHECK_CHILD', 'T_WRITABLE_EXE_DIR'}
CONDITIONS = frozenset(('if', 'ifdef', 'ifndef', 'elif'))
CPP_OPERATORS = (
    {'||': lambda a, b: int(bool(a or b))}, {'&&': lambda a, b: int(bool(a and b))},
    {'|': operator.or_}, {'^': operator.xor}, {'&': operator.and_},
    {'==': operator.eq, '!=': operator.ne}, {'<': operator.lt, '<=': operator.le,
                                           '>': operator.gt, '>=': operator.ge},
    {'<<': operator.lshift, '>>': operator.rshift}, {'+': operator.add, '-': operator.sub},
    {'*': operator.mul, '/': operator.floordiv, '%': operator.mod},
)


@dataclass(frozen=True)
class Unit:
    words: tuple
    locations: tuple
    voids: frozenset


@lru_cache(maxsize=512)
def chunks(source):
    source = TOKEN.sub(lambda m: ''.join('\n' if c == '\n' else ' ' for c in m[0])
                       if m[0].startswith(('//', '/*')) else m[0], source)
    parts = []
    line = 1
    for match in re.finditer(r'(?:[^\n]*\\\n)*[^\n]*(?:\n|$)', source):
        text = match[0]
        if not text:
            continue
        directive = DIRECTIVE.match(text.replace('\\\n', ' '))
        parts.append((line, directive.groups() if directive else None, text))
        line += text.count('\n')
    return tuple(parts)


@lru_cache(maxsize=512)
def header_guard(source):
    relevant = [(d, text) for _, d, text in chunks(source) if d or text.strip()]
    if len(relevant) >= 3:
        first, second, last = relevant[0][0], relevant[1][0], relevant[-1][0]
        if first and first[0] == 'ifndef' and second and last and last[0] == 'endif':
            if second[0] != 'define' or second[1].strip() != first[1].strip():
                return None
            depth = 0
            for index, (item, _) in enumerate(relevant):
                if item and item[0] in {'if', 'ifdef', 'ifndef'}:
                    depth += 1
                elif item and item[0] == 'endif':
                    depth -= 1
                    if depth == 0:
                        return first[1].strip() if index == len(relevant) - 1 else None
    return None


def arguments(words):
    return tuple(split(words, ',')) if words else ()


def expand(words, locations, macros, disabled=frozenset()):
    out, where, i = [], [], 0
    match = pairs(words)
    while i < len(words):
        name, location, end = words[i], locations[i], i + 1
        macro = macros.get(name) if name not in disabled else None
        if not macro or (macro[0] is not None and (words[end:end + 1] != ('(',) or end not in match)):
            out.append(name)
            where.append(location)
            i = end
            continue
        params, body = macro
        values = {}
        if params is not None:
            end = match[end] + 1
            args = arguments(words[i + 2:end - 1])
            values = dict(zip(params, args))
            if params[-1:] == ('...',):
                rest = args[len(params) - 1:]
                values['__VA_ARGS__'] = tuple(w for j, arg in enumerate(rest) for w in ((',',) if j else ()) + arg)
        substituted, j = [], 0
        while j < len(body):
            word = body[j]
            if word == '#' and j + 1 < len(body) and body[j + 1] in values:
                raw = ' '.join(values[body[j + 1]]).replace('\\', '\\\\').replace('"', '\\"')
                substituted.append('"' + raw + '"')
                j += 2
                continue
            if word == '##':
                operand = body[j + 1]
                right = values.get(operand, body[j + 1:j + 2])
                if operand == '__VA_ARGS__' and substituted[-1:] == [',']:
                    if right:
                        substituted.extend(right)
                    else:
                        substituted.pop()
                elif right and substituted:
                    substituted[-1] += right[0]
                    substituted.extend(right[1:])
                j += 2
                continue
            arg = values.get(word)
            if arg is not None and body[j + 1:j + 2] != ('##',):
                arg, _ = expand(arg, (location,) * len(arg), macros, disabled)
            substituted.extend((word,) if arg is None else arg)
            j += 1
        replacement = tuple(substituted)
        chunk, origins = expand(replacement, (location,) * len(replacement), macros, disabled | {name})


        if (chunk and chunk[-1] != name and chunk[-1] not in disabled and chunk[-1] in macros
                and macros[chunk[-1]][0] is not None and words[end:end + 1] == ('(',) and end in match):
            stop = match[end] + 1
            tail, trace = expand(chunk[-1:] + words[end:stop], origins[-1:] + locations[end:stop],
                                 macros, disabled | {name})
            chunk, origins, end = chunk[:-1] + tail, origins[:-1] + trace, stop
        out.extend(chunk)
        where.extend(origins)
        i = end
    return tuple(out), tuple(where)


def cpp_condition(text, defines, macros):
    text = re.sub(r'\bdefined\s*(?:\(\s*(\w+)\s*\)|(\w+))',
                  lambda m: str(int((m[1] or m[2]) in defines)), text)

    text = re.sub(r'\b__has_[a-zA-Z_]+\s*\([^()]*\)', '0', text)
    terms = tokens(text)
    terms, _ = expand(terms, (None,) * len(terms), macros)

    def scalar(expr):
        expr = unwrap(expr)
        match = pairs(expr)
        for level in CPP_OPERATORS:
            i, position = 0, None
            while i < len(expr):
                if i and expr[i] in level and not (expr[i] in {'+', '-'} and expr[i - 1] in '- + * / % << >> < > <= >= == != & | ^ && || ~ !'.split()):
                    position = i
                i = match.get(i, i) + 1
            if position is not None:
                op = expr[position]
                a = scalar(expr[:position])
                if (op == '||' and a) or (op == '&&' and not a):
                    return int(bool(a))
                return level[op](a, scalar(expr[position + 1:]))
        if expr[:1] in (('!',), ('~',), ('-',), ('+',)):
            return {'!': operator.not_, '~': operator.invert, '-': operator.neg, '+': operator.pos}[expr[0]](scalar(expr[1:]))
        if len(expr) == 1:
            literal = integer_literal(expr)
            if literal is not None:
                return literal
            if expr[0].isidentifier():
                return defines.get(expr[0], 0)
        raise ValueError(f'unsupported preprocessor condition: {text.strip()}')

    return bool(scalar(terms))


class Sources:
    def __init__(self, entries, include_dirs=(), project=None, text=None):
        self.entries = tuple(entries)
        self.include_dirs, self.project = tuple(include_dirs), project
        self.read = {None: text} if text is not None else {}
        self.test_dirs = tuple({p.parent for p in entries if p is not None})

    def code(self, path):
        if path not in self.read:
            self.read[path] = path.read_text()
        return self.read[path]

    @lru_cache(maxsize=8192)
    def resolve(self, path, name, quoted):
        if path is None:
            return None
        roots = (path.parent, *self.include_dirs) if quoted else self.include_dirs
        allowed = (*self.test_dirs, self.project) if self.project is not None else self.test_dirs
        for root in roots:
            target = (root / name).resolve()
            if any(target.is_relative_to(base) for base in allowed) and target.is_file():
                return target
        return None

    @lru_cache(maxsize=1024)
    def test_code(self, path):
        if path is not None and path.as_posix().endswith('/core/tests/runner.h'):
            return False
        return (path is None or any(path.is_relative_to(p) for p in self.test_dirs)
                or 'tests' in path.parts or path.suffix in {'.c', '.inc'}
                or ('TEST' in self.code(path) and re.search(r'\bTEST\s*\(', self.code(path)) is not None))

    @lru_cache(maxsize=1024)
    def flags(self, path):
        names, defined = set(), set()
        visiting = set()

        def discover(p):
            if p in visiting:
                return
            visiting.add(p)
            for _, directive, _ in chunks(self.code(p)):
                if not directive:
                    continue
                cmd, arg = directive
                if cmd in CONDITIONS:
                    names.update(w for w in tokens(arg) if w.isidentifier() and w not in {'defined', 'true', 'false'})
                elif cmd == 'define' and (m := DEFINE.fullmatch(arg.strip())):
                    defined.add(m[1])
                elif cmd == 'include' and (m := LOCAL_INCLUDE.fullmatch(arg.strip())):
                    candidate = self.resolve(p, m[1] or m[2], m[1] is not None)
                    if candidate is not None and self.test_code(candidate):
                        discover(candidate)

        discover(path)
        return names, defined

    def units(self, path):
        names, defined = self.flags(path)
        variables = sorted(names - set.union(*HOSTS) - CPP_LIMITS.keys() - defined)
        variants, hosts = {}, {}


        for host in HOSTS:
            hosts.setdefault(frozenset(host & names), host)
        for extra in product((0, 1), repeat=len(variables)):
            for host in hosts.values():
                defines = CPP_LIMITS | dict.fromkeys(host | {k for k, v in zip(variables, extra) if v}, 1)
                unit = self.preprocess(path, defines)
                key = unit.words, unit.locations
                variants[key] = variants.get(key, unit.voids) & unit.voids
        for (words, locations), voids in variants.items():
            yield Unit(words, locations, voids)

    def preprocess(self, entry, defines):
        macros, words, locations, voids = {}, [], [], set()
        stack, once = set(), set()

        def emit(path, part, line):
            text = ''.join(part)
            ts, trace, last = [], [], 0
            location = line if path is None else (path, line)
            for m in TOKEN.finditer(text):
                if delta := text.count('\n', last, m.start()):
                    line += delta
                    location = line if path is None else (path, line)
                last = m.start()
                ts.append(m[0])
                trace.append(location)
            expanded, where = expand(tuple(ts), tuple(trace), macros)
            words.extend(expanded)
            locations.extend(where)

        def visit(path):
            if path in once:
                return
            source = self.code(path)
            if header_guard(source) in defines:
                return
            if path in stack:
                raise ValueError(f'recursive unguarded include: {path}')
            stack.add(path)
            code = self.test_code(path)
            active, branch, part = True, [], []
            for line, directive, text in chunks(source):
                if not directive:
                    if active:
                        if code:
                            if not part:
                                first = line
                            part.append(text)
                        else:
                            voids.update(VOID_DECL.findall(text))
                    continue
                if part:
                    emit(path, part, first)
                    part.clear()
                cmd, value = directive
                try:
                    if cmd in CONDITIONS | {'else', 'endif'}:
                        if cmd == 'endif':
                            active, _ = branch.pop()
                        else:
                            parent, handled = branch.pop() if cmd in {'elif', 'else'} else (active, False)
                            if not parent or handled:
                                test = False
                            elif cmd in {'ifdef', 'ifndef'}:
                                test = (value.strip() in defines) == (cmd == 'ifdef')
                            else:
                                test = cmd == 'else' or cpp_condition(value, defines, macros)
                            active = parent and test
                            branch.append((parent, handled or test))
                    elif active and cmd == 'define':
                        name, params, body = DEFINE.fullmatch(value.strip()).groups()
                        owner = path.as_posix() if path is not None else ''
                        if not ((owner.endswith('/core/tests/runner.h') and name in RUNNER_MACROS)
                                or (owner.endswith('/nvn/nvn_vk.h') and name == 'VK')):
                            macros[name] = (None if params is None else tuple(p.strip() for p in params.split(',') if p.strip()),
                                            tokens(body))
                        defines[name] = 0 if not body.strip() else 1
                    elif active and cmd == 'undef':
                        macros.pop(value.strip(), None)
                        defines.pop(value.strip(), None)
                    elif active and cmd == 'include' and (m := LOCAL_INCLUDE.fullmatch(value.strip())):
                        target = self.resolve(path, m[1] or m[2], m[1] is not None)
                        if target is None:
                            if path is not None and m[1] is not None:
                                raise ValueError(f'unresolved quoted include "{m[1]}"')
                        else:
                            visit(target)
                    elif active and cmd == 'pragma' and value.strip() == 'once':
                        once.add(path)
                except (ValueError, IndexError, AttributeError) as exc:
                    raise ValueError(f'{path or "<test>"}:{line}: {exc}') from exc
            if part:
                emit(path, part, first)
            if branch:
                raise ValueError(f'{path}: unterminated preprocessor condition')
            stack.remove(path)

        visit(entry)
        return Unit(tuple(words), tuple(locations), frozenset(voids))