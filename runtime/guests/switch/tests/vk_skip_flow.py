from collections import deque
from dataclasses import dataclass, replace
from functools import lru_cache
import operator
import re


TOKEN = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\w+|&&|\|\||==|!=|>=|<=|<<|>>|->|\+\+|--|\+=|-=|\*=|/=|&=|\|=|\^=|\.\.\.|##|[^\s]''', re.S)
PAIRS = {'(': ')', '[': ']', '{': '}'}


def tokens(text):
    return tuple(m[0] for m in TOKEN.finditer(text) if not m[0].startswith(('//', '/*')))


@lru_cache(maxsize=1024)
def pairs(words):
    result, stack = {}, []
    for i, word in enumerate(words):
        if word in PAIRS:
            stack.append(i)
        elif stack and word == PAIRS[words[stack[-1]]]:
            result[stack.pop()] = i
    return result


def top(words):
    match = pairs(words)
    i = 0
    while i < len(words):
        yield i
        i = match.get(i, i) + 1


def split(words, sep):
    start = 0
    for i in top(words):
        if words[i] == sep:
            yield words[start:i]
            start = i + 1
    yield words[start:]


def unwrap(words):
    while words[:1] == ('(',) and pairs(words).get(0) == len(words) - 1:
        words = words[1:-1]
    return words


def question(words):
    first, depth = None, 0
    for i in top(words):
        if words[i] == '?':
            if first is None:
                first = i
            depth += 1
        elif words[i] == ':' and first is not None:
            depth -= 1
            if depth == 0:
                return first, i
    return None


@dataclass(frozen=True)
class Stmt:
    op: str
    line: int
    expr: tuple = ()
    children: tuple = ()


class Syntax:
    def __init__(self, words, lines):
        self.words, self.lines = words, lines
        self.match = pairs(words)
        self.i = 0

    def until(self, *ends):
        first = self.i
        while self.i < len(self.words) and self.words[self.i] not in ends:
            self.i = self.match.get(self.i, self.i) + 1
        return self.words[first:self.i]

    def group(self):
        i = self.i
        self.i = self.match[i] + 1
        return self.words[i + 1:self.i - 1]

    def statement(self):
        i = self.i
        word, line = self.words[i], self.lines[i]
        self.i += 1
        if word == '{':
            children = []
            while self.i < self.match[i]:
                children.append(self.statement())
            self.i += 1
            return Stmt('block', line, children=tuple(children))
        if word in {'if', 'for', 'while', 'switch'}:
            condition = self.group()
            children = [self.statement()]
            if word == 'if' and self.words[self.i:self.i + 1] == ('else',):
                self.i += 1
                children.append(self.statement())
            return Stmt(word, line, condition, tuple(children))
        if word == 'do':
            body = self.statement()
            self.i += 1
            expr = self.group()
            self.i += 1
            return Stmt(word, line, expr, (body,))
        if word in {'case', 'default'} or self.words[self.i:self.i + 1] == (':',):
            expr = self.until(':')
            self.i += 1
            return Stmt(word if word in {'case', 'default'} else 'label', line, (word,) + expr)
        if word not in {'return', 'goto', 'break', 'continue'}:
            self.i -= 1
            word = 'expr'
        expr = self.until(';')
        self.i += 1
        return Stmt(word, line, expr)

    def functions(self):
        start = 0
        while self.i < len(self.words):
            if self.words[self.i] == ';':
                self.i += 1
                start = self.i
                continue
            if self.words[self.i] != '(' or self.i not in self.match:
                self.i = self.match.get(self.i, self.i) + 1
                continue
            ident = self.words[self.i - 1]
            prefix = self.words[start:self.i - 1]
            params = self.group()
            if (self.words[self.i:self.i + 1] != ('{',) or not ident.isidentifier()
                    or '=' in prefix or ident == '__attribute__'):
                continue
            body_end = self.lines[self.match[self.i]]
            body = self.statement()
            if ident == 'TEST' and len(params) == 1:
                yield params[0], True, True, True, (), body, body_end
            else:
                names = tuple(p[-1] if p and p[-1].isidentifier() else '' for p in split(params, ','))
                yield ident, 'static' in prefix, False, prefix[-1:] == ('void',), names, body, body_end
            start = self.i


class Graph:
    def __init__(self, body, end):
        self.nodes, self.labels, self.joins, self.arms, self.loops = [], {}, {}, {}, {}
        self.end = self.add('end', end)
        self.entry = self.lower(body, self.end)

    def add(self, op, line, expr=(), *edges):
        self.nodes.append((op, line, expr, edges))
        return len(self.nodes) - 1

    def lower(self, stmt, after, break_to=None, next_iter=None, cases=None):
        op, line, expr, children = stmt.op, stmt.line, stmt.expr, stmt.children
        if op == 'block':
            for child in reversed(children):
                after = self.lower(child, after, break_to, next_iter, cases)
            return after
        if op == 'if':
            yes = self.lower(children[0], after, break_to, next_iter, cases)
            no = self.lower(children[1], after, break_to, next_iter, cases) if len(children) == 2 else after
            node = self.add('branch', line, expr, yes, no)
            self.joins[node] = after
            return node
        if op == 'switch':
            arms = []
            join = self.add('join', line, (), after)
            self.lower(children[0], join, (join, join), next_iter, arms)
            if not any(case is None for case, _ in arms):
                arms.append((None, join))
            node = self.add('switch', line, expr, *(target for _, target in arms))
            self.joins[node], self.arms[node] = join, tuple(arms)
            return node
        if op in {'for', 'while', 'do'}:
            init, condition, step = tuple(split(expr, ';')) if op == 'for' else ((), expr, ())
            branch = self.add('branch', line)
            increment = self.add('expr', line, step, branch) if step else branch
            body = self.lower(children[0], increment, (after, branch), (increment, branch), cases)

            self.loops[branch] = (increment, len(self.nodes))
            self.nodes[branch] = ('branch', line, condition or ('true',), (body, after))
            if op == 'do':
                return body
            first = branch
            if init and (binding := assignment(init)):
                variable, op, initial = binding
                if (op == '=' and len(condition) == 3 and condition[0] == variable
                        and condition[1] in ORDER and (a := integer_literal(initial)) is not None
                        and (b := integer_literal(condition[2:])) is not None):
                    first = body if ORDER[condition[1]](a, b) else after
            return self.add('expr', line, init, first) if init else branch
        if op == 'label':
            self.labels[expr[0]] = after
            return after
        if op in {'case', 'default'}:
            if cases is not None:
                cases.append((expr[1:] if op == 'case' else None, after))
            return after
        if op in {'break', 'continue'}:
            target = break_to if op == 'break' else next_iter
            if target is None:
                raise ValueError(f'{op} outside a loop or switch at line {line}')
            destination, scope = target
            return self.add('transfer', line, (scope, op == 'break'), destination)
        return self.add(op, line, expr, after)

CONSOLE = frozenset('printf vprintf puts putchar perror wprintf vwprintf putwchar rl_log'.split())
STREAM = {**dict.fromkeys(('fprintf', 'vfprintf', 'fwprintf', 'vfwprintf'), 0),
          **dict.fromkeys(('fputs', 'fputc', 'putc', 'fputws', 'fputwc', 'putwc'), 1), 'fwrite': 3}
DESCRIPTOR = frozenset(('dprintf', 'vdprintf', 'write', 'writev'))
GUARDS = frozenset(('T_NEED_VK', 'T_NEED_NVN', 'T_NEED_NVN_READY', 'T_NEED_FEATURE',
                    'T_FIXTURE', 'T_CHECK_SETUP', 'T_PREREQUISITE', 'T_CI_PREREQUISITE', 't_need_vk',
                    't_need_feature', 't_check_setup', 't_fixture', 't_need_prerequisite', 't_ci_prerequisite'))
DEVICE = re.compile(r'(?:\w*_)?device_(?:probe|probe_status|ready)$|nvn_vk_probe_status$')
FEATURE_QUERY = re.compile(r'(?:\w*_)?features?(?:_\w+)?$|\w*Features\w*|\w+_(?:supported|offered)$|'
                           r'\w+_can_\w+|native_astc$|host_samples$|nvn_pipe_(?:uses_libraries|cache_bytes)$|'
                           r'nvn_vk_address_replay$|rl_vk_device_map_mode$|sizeof$')
ASSIGNMENT = frozenset(('=', '+=', '-=', '*=', '/=', '&=', '|=', '^='))
ORDER = {'<': operator.lt, '<=': operator.le, '>': operator.gt, '>=': operator.ge}
STD_STREAMS = frozenset(('stdin', 'stdout', 'stderr', 'STDIN_FILENO', 'STDOUT_FILENO', 'STDERR_FILENO',
                         '0', '1', '2'))



NON_STATUS_CALLS = frozenset(('memcpy', 'memmove', 'memset', 'strcpy', 'strncpy', 'strcat', 'strncat', 'free',
                              'rl_st8', 'rl_st16', 'rl_st32', 'rl_st64', 'rl_dirty_test_rule',
                              't_note', 't_skip', 't_fail', 'T_CHECK_CHILD', 'T_WRITABLE_EXE_DIR',
                              't_check_child', 'exit', '_exit', '_Exit', 'abort', 'longjmp', 'pthread_exit'))


@lru_cache(maxsize=8192)
def assignment(expr):
    for i in top(expr):
        if i and expr[i] in ASSIGNMENT and expr[i - 1].isidentifier():

            if i >= 2 and expr[i - 2] in {'.', '->'}:
                return None
            return expr[i - 1], expr[i], expr[i + 1:]
    return None


def direct_call(expr):
    if len(expr) > 2 and expr[0].isidentifier() and expr[1] == '(' and pairs(expr).get(1) == len(expr) - 1:
        return expr[0], tuple(split(expr[2:-1], ',')) if len(expr) > 3 else ()
    return None


def nested(expr):
    match = pairs(expr)
    i = 0
    while i < len(expr):
        if expr[i].isidentifier() and expr[i + 1:i + 2] == ('(',) and i + 1 in match:
            end = match[i + 1] + 1
            if expr[i] != 'sizeof':
                yield expr[i:end]
            i = end
        elif i in match:
            yield expr[i + 1:match[i]]
            i = match[i] + 1
        else:
            i += 1


def integer_literal(expr):
    expr = unwrap(expr)
    if len(expr) == 1 and re.fullmatch(r'(?:0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*', expr[0]):
        text = expr[0].rstrip('uUlL')
        return int(text, 16 if text.lower().startswith('0x') else 8 if text.startswith('0') else 10)
    return None


def truth_value(expr):
    if expr in (('false',), ('NULL',), ('nullptr',)):
        return False
    if expr == ('true',):
        return True
    value = integer_literal(expr)
    return None if value is None else bool(value)


def positive_size(expr, constants):
    expr = unwrap(expr)
    if len(expr) == 1:
        return (integer_literal(expr) or constants.get(expr[0], 0)) > 0
    if expr[:1] == ('sizeof',):
        sizes = list(split(expr, '/'))
        if len(sizes) == 2 and sizes[1][:1] == ('sizeof',):
            a, b = (unwrap(part[1:]) for part in sizes)
            return len(a) == 1 and b in (a + ('[', '0', ']'), ('*',) + a)
        operand = unwrap(expr[1:])
        return bool(operand) and (pairs(expr).get(1) == len(expr) - 1 or len(operand) == 1
                                  or operand[:1] == ('*',) and len(operand) == 2
                                  or pairs(operand).get(1) == len(operand) - 1 and operand[1] == '[')
    return False


@dataclass(frozen=True)
class Flow:
    stopped: bool = False
    checked: bool = False
    child: bool = False
    streams: frozenset = frozenset()
    pending: frozenset = frozenset()
    setup: frozenset = frozenset()
    bypassed: bool = False
    ignored: tuple | None = None
    feature_skip: int | tuple | None = None
    skip_loops: frozenset = frozenset()
    must_return: bool = False
    facts: frozenset = frozenset()

    def set(self, name, value):
        facts = frozenset((k, v) for k, v in self.facts if k != name)
        if value is not None:
            facts |= {(name, value)}
        return self if facts == self.facts else replace(self, facts=facts)

    def get(self, name):
        return next((value for key, value in self.facts if key == name), None)


def assume(flow, expr, value=True):
    expr = unwrap(expr)
    if len(expr) == 1 and expr[0].isidentifier() and truth_value(expr) is None:
        return flow.set(expr[0], value)
    if expr[:1] == ('!',):
        return assume(flow, expr[1:], not value)
    if len(expr) == 3 and expr[1] in {'!=', '=='} and truth_value(expr[2:]) is False:
        return assume(flow, expr[:1], value == (expr[1] == '!='))
    return flow


class Function:
    def __init__(self, root, void, params, body, end, scope, voids):
        self.root, self.void, self.params = root, void, params
        self.scope, self.voids = scope, voids
        self.body, self.end = body, end
        self.graph = None

    def prepare(self):
        if self.graph is not None:
            return
        self.graph = Graph(self.body, self.end)
        self.assignments, self.constants = {}, {}
        for op, _, expr, _ in self.graph.nodes:
            if op == 'expr' and expr[:2] == ('enum', '{'):
                value = -1
                for item in split(expr[2:pairs(expr)[1]], ','):
                    if not item:
                        continue
                    value = integer_literal(item[2:]) if item[1:2] == ('=',) else None if value is None else value + 1
                    if value is not None:
                        self.constants[item[0]] = value
            if op == 'expr' and (binding := assignment(expr)):
                name, operator, rhs = binding
                if operator == '=':
                    self.assignments.setdefault(name, set()).add(rhs)

        self.interesting = {w for op, _, expr, _ in self.graph.nodes
                            if op in {'branch', 'switch', 'return'} or {'CHECK', 'CHECK_EQ'} & set(expr) or set(expr) & GUARDS
                            for w in expr if w.isidentifier()}

        while True:
            additions = {w for key in self.interesting for rhs in self.assignments.get(key, ())
                         for w in rhs if w.isidentifier()} - self.interesting
            if not additions:
                break
            self.interesting.update(additions)
        self.live = [set() for _ in self.graph.nodes]
        uses = []
        for op, _, expr, edges in self.graph.nodes:
            binding = assignment(expr) if op == 'expr' else None
            name = binding[0] if binding and binding[1] == '=' else None
            read = binding[2] if name is not None else expr
            successors = (self.graph.labels[expr[0]],) if op == 'goto' and expr[0] in self.graph.labels else edges
            if op == 'return':
                successors = ()
            uses.append((self.interesting.intersection(read), name, successors))
        changed = True
        while changed:
            changed = False
            for i, (read, name, successors) in enumerate(uses):
                needed = read | (set().union(*(self.live[j] for j in successors)) - {name})
                if needed != self.live[i]:
                    self.live[i] = needed
                    changed = True


class Audit:
    def __init__(self, units=()):
        self.roots, self.external = [], {}
        self.findings, self.cache, self.active = set(), {}, set()
        for unit in units:
            self.add_unit(unit)

    def add_unit(self, unit):
        words, locations, voids = unit.words, unit.locations, set(unit.voids)
        voids.update(words[i] for i in range(1, len(words) - 1)
                     if words[i - 1] == 'void' and words[i].isidentifier() and words[i + 1] == '(')
        voids = frozenset(voids)
        scope = {}
        for name, private, root, void, params, body, end in Syntax(words, locations).functions():
            fun = Function(root, void, params, body, end, scope, voids)
            scope[name] = fun
            if root:
                self.roots.append(fun)
            if not private:
                self.external.setdefault(name, []).append(fun)

    def lookup(self, fun, name):


        here = fun.scope.get(name)
        if here is not None:
            return (here,)
        return self.external.get(name, ())

    def run(self):
        for fun in self.roots:
            self.analyze(fun, Flow())


            self.cache.clear()
            fun.graph, fun.live = None, None
        return self.findings

    def report(self, line, message):
        self.findings.add((line, message))

    def report_loop_skip(self, line):
        self.report(line, 'return from the test on a mandatory feature skip, or classify it after checking all adapter or variant candidates')

    def analyze(self, fun, entry):


        key = fun, entry
        if key in self.cache:
            return self.cache[key]
        if key in self.active:

            return {(entry.stopped, False, entry.child, entry.ignored, None, False, None)}
        self.active.add(key)
        fun.prepare()
        graph = fun.graph
        start = (graph.entry, entry)
        work, seen, returns = deque([start]), {start}, set()

        def skip_loops(out):
            if out.feature_skip is not None and state.feature_skip is None:
                return out.skip_loops | {start for start, (_, end) in graph.loops.items() if start <= node < end}
            return out.skip_loops

        def send(target, out):
            outstanding = skip_loops(out)
            if outstanding:


                crossed = {start for start in outstanding
                           if target == graph.loops[start][0] or not start <= target < graph.loops[start][1]}
                if crossed:
                    self.report_loop_skip(out.feature_skip)
                    outstanding -= crossed
            out = replace(out, facts=frozenset((k, v) for k, v in out.facts if k in fun.live[target]),
                          pending=out.pending - {target}, setup=out.setup - {target}, skip_loops=outstanding)
            step = target, out
            if step not in seen:
                seen.add(step)
                work.append(step)

        def finish(out, value=None):
            returns.add((out.stopped, out.checked, out.child, out.ignored, out.feature_skip,
                         out.must_return or bool(skip_loops(out)), value))

        while work:
            node, state = work.popleft()
            op, line, expr, edges = graph.nodes[node]
            if op == 'end':
                if fun.root and state.must_return:
                    self.report_loop_skip(state.feature_skip)
                if not state.stopped and ((fun.root and not state.checked) or state.pending or state.bypassed):
                    self.report(line, 'fallthrough without a runner outcome')
                finish(state)
                continue
            if op == 'transfer':
                scope, breaking = expr
                send(edges[0], replace(state, pending=frozenset(join for join in state.pending if join < scope),
                                       setup=frozenset(join for join in state.setup if join < scope),
                                       bypassed=state.bypassed or (breaking and any(join >= scope for join in state.setup))))
                continue
            if op == 'goto':
                if expr and expr[0] in graph.labels:
                    send(graph.labels[expr[0]], state)
                else:
                    self.report(line, 'unresolved goto in runner outcome audit')
                continue
            if op == 'expr' and expr[:2] in (('CHECK', '('), ('CHECK_EQ', '(')) and (call := direct_call(expr)):
                what, args = call
                predicate = args[0] if what == 'CHECK' else ('(',) + args[0] + (')', '==', '(') + args[1] + (')',)
                for out, value in self.evaluate(fun, line, predicate, state):
                    if value is not True:

                        finish(replace(out, stopped=True, feature_skip=None, skip_loops=frozenset(), must_return=False))
                    if value is not False:
                        send(edges[0], replace(assume(out, predicate), checked=True))
                continue
            if op == 'expr' and not state.stopped and state.ignored is None:
                name = self.discarded_external(fun, expr)
                if name is not None:
                    state = replace(state, ignored=(line, name))
            results = self.evaluate(fun, line, expr, state)
            ambiguous = op == 'branch' and len({value for _, value in results}) != 1
            for out, value in results:
                if op == 'return':
                    if not out.stopped and (out.pending or out.bypassed
                                            or (fun.root and not (out.checked and edges[0] == graph.end))):
                        self.report(line, 'early return without a runner outcome')
                    finish(out, value)
                elif op == 'branch':
                    for i, truth in enumerate((True, False)):
                        if value is None or value == truth:


                            join = graph.joins.get(node)
                            branch = out
                            if join is not None and fun.void and not out.stopped:
                                unchecked = self.unchecked_arm(fun, expr, truth)
                                if unchecked or (fun.root and (value is None or ambiguous)):
                                    branch = replace(out, pending=out.pending | {join})
                                if unchecked:
                                    branch = replace(assume(branch, expr, truth), setup=out.setup | {join})
                            send(edges[i], branch)
                elif op == 'switch':
                    join = graph.joins[node]
                    has_zero = any(case and truth_value(unwrap(case)) is False for case, _ in graph.arms[node])
                    for case, target in graph.arms[node]:
                        zero = case is not None and truth_value(unwrap(case)) is False
                        if (value is True and zero) or (value is False and has_zero and not zero):
                            continue
                        if not out.stopped and zero and self.unchecked_arm(fun, expr, False):
                            send(target, replace(out, pending=out.pending | {join}, setup=out.setup | {join}))
                        else:
                            send(target, out)
                else:
                    for edge in edges:
                        send(edge, out)
        self.active.remove(key)
        self.cache[key] = returns
        return returns

    def evaluate(self, fun, line, expr, flow):
        expr = unwrap(expr)
        if not expr:
            return {(flow, None)}
        known = truth_value(expr)
        if known is not None:
            return {(flow, known)}
        if len(expr) == 1:
            name = expr[0]
            return {(flow, bool(fun.constants[name]) if name in fun.constants else flow.get(name))}
        terms = list(split(expr, ','))
        if len(terms) > 1:

            return self.sequence(fun, line, terms, flow)
        if binding := assignment(expr):
            name, operator, rhs = binding
            return {(out.set(name, val if operator == '=' else None) if name in fun.interesting else out, val)
                    for out, val in self.evaluate(fun, line, rhs, flow)}
        if marks := question(expr):
            question_at, colon = marks
            return {result for out, val in self.evaluate(fun, line, expr[:question_at], flow)
                    for branch in ((expr[question_at + 1:colon],) if val is True else (expr[colon + 1:],)
                                   if val is False else (expr[question_at + 1:colon], expr[colon + 1:]))
                    for result in self.evaluate(fun, line, branch, out)}
        for op, stop in (('||', True), ('&&', False)):
            parts = list(split(expr, op))
            if len(parts) > 1:
                paths, short = {(flow, None)}, set()
                for part in parts:
                    paths = {res for out, _ in paths for res in self.evaluate(fun, line, part, out)}
                    short.update((out, stop) for out, val in paths if val is None or val == stop)
                    paths = {(out, not stop) for out, val in paths if val is None or val != stop}
                return paths | short
        for op in ('==', '!='):
            parts = list(split(expr, op))
            if len(parts) == 2:

                return {(b, (x == y) == (op == '==') if x is not None and y is not None
                         and (not x or not y or parts[0] == parts[1]) else None)
                        for a, x in self.evaluate(fun, line, parts[0], flow)
                        for b, y in self.evaluate(fun, line, parts[1], a)}
        for op in ('<', '<=', '>', '>='):
            parts = list(split(expr, op))
            if len(parts) == 2:
                left, right = parts if op in {'<', '<='} else parts[::-1]
                return {(b, True if x is False and (positive_size(right, fun.constants)
                                                    or y is False and op in {'<=', '>='})
                         else False if (x is False and y is False or positive_size(left, fun.constants)
                                        and y is False) else None)
                        for a, x in self.evaluate(fun, line, left, flow)
                        for b, y in self.evaluate(fun, line, right, a)}
        if expr[0] == '!' and all(expr[i] not in {'<', '>', '<=', '>=', '&', '|', '+', '-', '*', '/', '%'}
                                  for i in top(expr[1:]) if i):
            return {(out, None if val is None else not val) for out, val in self.evaluate(fun, line, expr[1:], flow)}
        if len(expr) == 2 and ('++' in expr or '--' in expr):
            name, op = expr if expr[0].isidentifier() else expr[::-1]
            return {(flow.set(name, True if flow.get(name) is False else None)
                     if name in fun.interesting else flow, None)}
        if call := direct_call(expr):
            return self.call(fun, line, *call, flow)

        return {(out, None) for out, _ in self.sequence(fun, line, nested(expr), flow)}

    def sequence(self, fun, line, expressions, flow):
        paths = {(flow, None)}
        for expr in expressions:
            paths = {new for out, _ in paths for new in self.evaluate(fun, line, expr, out)}
        return paths

    def origins(self, fun, expr, prior=frozenset()):
        expr = unwrap(expr)
        if len(expr) == 1 and expr[0] not in prior and expr[0] in fun.assignments:
            for rhs in fun.assignments[expr[0]]:
                yield from self.origins(fun, rhs, prior | {expr[0]})
        else:
            yield expr

    def unchecked_arm(self, fun, expr, truth):
        expr = unwrap(expr)
        for op in ('||', '&&'):
            parts = list(split(expr, op))
            if len(parts) > 1:
                return any(self.unchecked_arm(fun, part, truth) for part in parts)
        if expr[:1] == ('!',):
            return self.unchecked_arm(fun, expr[1:], not truth)
        if len(expr) == 3 and expr[1] in {'==', '!='} and truth_value(expr[2:]) is False:
            return self.unchecked_arm(fun, expr[:1], truth == (expr[1] == '!='))
        if truth:
            return False
        return any((call := direct_call(origin)) and call[0] not in GUARDS and call[0] != 't_stopped'
                   and not call[0].startswith('__atomic_') for origin in self.origins(fun, expr))

    def device_valid(self, fun, expr, prior=frozenset()):
        for origin in self.origins(fun, expr):
            if not direct_call(origin) or not DEVICE.fullmatch(origin[0]) or origin[0] in prior:
                return False
            for helper in self.lookup(fun, origin[0]):
                helper.prepare()
                exits = [rhs for op, _, rhs, _ in helper.graph.nodes if op == 'return']
                if not exits or not all(self.device_valid(helper, rhs, prior | {origin[0]}) for rhs in exits):
                    return False
        return True

    def feature_valid(self, fun, expr, prior=frozenset(), helpers=frozenset()):
        expr = unwrap(expr)
        if call := direct_call(expr):
            name, args = call
            if name == 'VK':
                return bool(args and args[0][:1] and args[0][0].startswith('vkGetPhysicalDevice'))
            if not FEATURE_QUERY.fullmatch(name) or DEVICE.fullmatch(name) or name in helpers:
                return False
            for helper in self.lookup(fun, name):
                helper.prepare()
                exits = [rhs for op, _, rhs, _ in helper.graph.nodes if op == 'return']
                if not exits or not all(self.feature_valid(helper, rhs, helpers=helpers | {name}) for rhs in exits):
                    return False
            return True
        for inner in nested(expr):
            if not self.feature_valid(fun, inner, prior, helpers):
                return False
        for i in top(expr):
            name = expr[i]
            if (name not in prior and name in fun.assignments and (not i or expr[i-1] not in {'.', '->'})
                    and expr[i+1:i+2] not in (('.',), ('->',))):
                if not all(self.feature_valid(fun, rhs, prior | {name}, helpers) for rhs in fun.assignments[name]):
                    return False
        return True

    def streams(self, fun, expr, state):
        atoms = {o[0] for o in self.origins(fun, expr) if len(o) == 1}
        return (atoms & STD_STREAMS) | {sink for param, sink in state.streams if param in atoms}

    def discarded_external(self, fun, expr):
        expr = unwrap(expr)
        if expr[:3] == ('(', 'void', ')'):
            expr = unwrap(expr[3:])
        if (call := direct_call(expr)) and not self.lookup(fun, call[0]):
            name = call[0]
            if (name not in fun.voids and name not in GUARDS and name not in NON_STATUS_CALLS
                    and not name.startswith('__atomic_')):
                return name
        return None

    def verify_skip(self, out):
        if not out.stopped and out.ignored:
            line, name = out.ignored
            self.report(line, f'unchecked result of {name} on a runner skip path')

    def call(self, fun, line, name, args, flow):


        paths = {(flow, ())}
        for arg in args:
            paths = {(out, values + (val,)) for state, values in paths
                     for out, val in self.evaluate(fun, line, arg, state)}
        if name in CONSOLE or name in STREAM or name in DESCRIPTOR:
            index = STREAM.get(name, 0)
            stream = unwrap(args[index]) if len(args) > index else ()
            outputs = self.streams(fun, stream, flow)
            if (name in CONSOLE or (name in STREAM and outputs & {'stdout', 'stderr'})
                    or (name in DESCRIPTOR and outputs & {'1', '2', 'STDOUT_FILENO', 'STDERR_FILENO'})):
                self.report(line, 'direct console output; use the runner')
        if name in GUARDS:
            if name in {'T_NEED_VK', 't_need_vk'} and (not args or not self.device_valid(fun, args[0])):
                self.report(line, 'use a single typed device probe; check setup and features separately')
            if name == 'T_NEED_NVN' and (not args or any(
                    any(origin[i] in {'&&', '||', '?', '!', '==', '!='} or direct_call(origin)
                        for i in top(origin)) for origin in self.origins(fun, args[0]))):
                self.report(line, 'pass only the probe output pointer to T_NEED_NVN')
            if name in {'T_NEED_FEATURE', 't_need_feature'} and (
                    len(args) < 2 or unwrap(args[0]) == ('""',) or not self.feature_valid(fun, args[1])):
                self.report(line, 'check the operation; only advertised feature probes may skip')


            index = int(name in {'T_NEED_FEATURE', 't_need_feature', 'T_PREREQUISITE', 't_need_prerequisite',
                                 'T_CI_PREREQUISITE', 't_ci_prerequisite'})
            result = set()
            for out, values in paths:
                val = values[index] if len(values) > index else None
                if name in {'T_NEED_VK', 't_need_vk', 'T_NEED_NVN', 'T_NEED_NVN_READY'}:
                    val = None
                if val is not False:
                    result.add((out, True))
                if val is not True or name in {'T_NEED_FEATURE', 't_need_feature'}:
                    if name not in {'T_CHECK_SETUP', 'T_FIXTURE', 't_check_setup', 't_fixture'}:
                        self.verify_skip(out)
                    feature_skip = out.feature_skip
                    if name in {'T_NEED_FEATURE', 't_need_feature'} and feature_skip is None:
                        feature_skip = line
                    result.add((replace(out, stopped=True, feature_skip=feature_skip), False))
            return result
        if name == 't_stopped':
            return {(out, out.stopped) for out, _ in paths}
        if name == 't_skip':
            for out, _ in paths:
                self.verify_skip(out)
            return {(replace(out, stopped=True, feature_skip=out.feature_skip or line), None) for out, _ in paths}
        if name == 't_fail':
            return {(replace(out, stopped=True, feature_skip=None, skip_loops=frozenset(), must_return=False), None)
                    for out, _ in paths}
        if name in {'T_CHECK_CHILD', 't_check_child', 'T_WRITABLE_EXE_DIR'}:
            return {(choice, None) for out, _ in paths
                    for choice in (replace(out, stopped=True), replace(out, checked=True))}
        if name == 'fork':
            return {(branch, value) for out, _ in paths for branch, value in ((replace(out, child=True), False), (out, True))}
        if name in {'exit', '_exit', '_Exit', 'abort', 'longjmp', 'pthread_exit'}:


            if name in {'exit', '_exit', '_Exit'}:
                status = integer_literal(args[0]) if args else None
                if any(not out.child and not out.stopped and (status == 77 or
                       status in {None, 0} and (not out.checked or out.pending)) for out, _ in paths):
                    self.report(line, 'process exit without a runner outcome')
            return set()
        if targets := self.lookup(fun, name):
            return {(replace(out, stopped=stop, checked=out.checked or checked, child=child, ignored=ignored,
                             feature_skip=out.feature_skip or skipped, must_return=out.must_return or must_return), value)
                    for target in targets for out, values in paths
                    for entry in (Flow(stopped=out.stopped, child=out.child, ignored=out.ignored, streams=frozenset(
                        (param, sink) for param, arg in zip(target.params, args) if param
                        for sink in self.streams(fun, arg, flow)), facts=frozenset(
                        (param, val) for param, val in zip(target.params, values) if param and val is not None)),)
                    for stop, checked, child, ignored, skipped, must_return, value in self.analyze(target, entry)}
        return {(out, None) for out, _ in paths}