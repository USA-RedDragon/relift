#!/usr/bin/env python3
"""The runtime charter: runtime/core names no guest OS and no guest CPU.

The C twin of relift/tests/workspace_charter.rs. The core of the C runtime
must build for any guest (other consoles, PowerPC, MIPS, x86, big-endian,
32-bit), so:

- core_includes_nothing_above_it: every #include in runtime/core resolves
  inside runtime/core (or is a system header), and none names a header that
  lives under runtime/cpus or runtime/guests.
- core_spells_no_guest_word: no file under runtime/core matches a rule of
  DENYLIST, except the (file, rule) pairs in allow.txt, each with a reason.
- guests_do_not_encode_capture_formats: guests call the core PNG/WAV writers
  instead of serializing their own PNG chunks or RIFF headers.
- every_allowance_is_used: each allow.txt entry still matches, so the list
  only shrinks.
- guests_use_core_audio_pacing: player loops must use relift/pacing.h instead
  of observing the output queue directly or computing their own frame waits.
  The one non-waiting device-sink admission check is pinned to its
  write-or-drop form.

Each absence rule has a presence control, so an empty walk or a broken
pattern cannot pass: the walk must find the core's sources, headers and
tests; the include rule must reject at least one include of the CPU and
guest layers; every rule must match its own sample; and the denylist must hit
at least one file under runtime/guests/switch, runtime/cpus/arm64 or
runtime/cpus/mips.

Run from anywhere: python3 runtime/charter/check.py. Exit status 1 on any
failure. Native ownership checks require Clang and nm; WASI ownership requires
Zig and llvm-objdump.
"""

import os
import re
import sys

from ownership import check as check_ownership
from pacing_controls import deadline_controls
from wasm_objects import check_objects

HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = os.path.dirname(HERE)
CORE = os.path.join(RUNTIME, "core")
GUESTS = os.path.join(RUNTIME, "guests")
ABOVE = [os.path.join(RUNTIME, "cpus"), os.path.join(RUNTIME, "chips"), GUESTS]
CONTROLS = [os.path.join(RUNTIME, "guests", "switch"), os.path.join(RUNTIME, "cpus", "arm64"),
            os.path.join(RUNTIME, "cpus", "mips")]
ALLOW = os.path.join(HERE, "allow.txt")

# (rule, pattern, sample the pattern must match, what it guards against)
DENYLIST = [
    ("horizon", r"(?i)horizon(?!tal)", "the Horizon kernel", "the Switch OS"),
    ("svc", r"(?i)\bsvc|_svc\b|svc_", "trace_svc", "Horizon supervisor calls"),
    ("npdm", r"(?i)npdm", "the NPDM's width", "Switch program metadata"),
    ("nn-sdk", r"\bnn::|\bnnSdk\b", "nn::os::Mutex", "the Switch SDK"),
    ("switch-console", r"\bSwitch\b|(?i:nintendo)", "the Switch layer", "the console by name"),
    ("horizon-kernel", r"\b(?:hos|HOS|kobj|KOBJ)_|\bKR_[A-Z]|\b(?:HIPC|CMIF|TIPC)\b|\bsm:", "hos_lock()",
     "Horizon kernel and IPC names"),
    ("a64-system-registers", r"(?i)tpidr|fpcr|fpsr|nzcv|cnt(?:pct|vct|frq)|dczid|ctr_el|_el[0-3]\b",
     "tpidrro_el0", "ARM64 system registers"),
    ("a64-isa", r"(?i)aarch64|arm64|armv8|\ba64\b|cortex|aapcs|\b(?:ldx[rp]|stx[rp]|ldaxr|stlxr|clrex|wfe|sevl?|udf|brk|hlt)\b",
     "AArch64 LDXR", "ARM64 architecture and instruction names"),
    ("register-file", r"->(?:x|w|v)\[|\bx\[3[01]\]|\bx30\b|\blr\b", "c->x[30]", "reads of a guest register file"),
    ("page-4k", r"(?i)4 ?KiB|\b0x1000ull\b|RL_GUEST_PAGE", "the 4 KiB map", "a fixed guest page size"),
    ("horizon-clock", r"(?i)19[.,]2 ?MHz|19200000|\b12u?\) ?/ ?625", "19.2 MHz", "the Switch counter rate"),
    ("mips-cp0", r"(?i)vr4300|\bcp0_|\bcop[012]\b|fcr31|\bx?kseg[0-3]\b|\bkuseg\b|\beret\b|\bentry_?hi\b|\bbadvaddr\b",
     "the VR4300 CP0 kseg0", "VR4300 coprocessor 0 and FPU names"),
    ("address-widths", r"\b3[69]-bit\b|\b2\^3[69]\b|\(36 or 39\)", "the 36-bit layout", "Switch address space widths"),
]

PNG_TAG = r'"(?:IHDR|IDAT|IEND)"'
RIFF_TAG = r'"RIFF[^"\n]*"'
MEDIA_DENYLIST = [
    ("png-chunk-writer",
     r'(?i)\b\w*(?:png\w*chunk|chunk\w*png)\w*\s*\([^;{}]*\)\s*\{'
     r'|\b(?:\w*chunk\w*|fwrite|memcpy|memmove|fputs)\s*\(\s*(?:[^,;{}]+,\s*)?'
     + PNG_TAG + r'(?=\s*[,\)])',
     'static void png_chunk(FILE *f) { }', "guest PNG chunk serialization"),
    ("riff-header-writer",
     r'(?i)\b\w*(?:wav\w*header|riff\w*header)\w*\s*\([^;{}]*\)\s*\{'
     r'|\b(?:fwrite|memcpy|memmove|fputs)\s*\(\s*(?:[^,;{}]+,\s*)?' + RIFF_TAG + r'(?=\s*[,\)])'
     r'|\[[^\]\n]*\]\s*=\s*(?:\{\s*)?' + RIFF_TAG,
     'static void wav_header(FILE *f) { }', "guest RIFF header serialization"),
]
MEDIA_CONTROLS = [
    ('png-chunk-writer', 'emit_chunk(f, "IHDR", data, n);'),
    ('riff-header-writer', 'fwrite("RIFF", 1, 4, f);'),
    ('riff-header-writer', 'uint8_t h[44] = "RIFFxxxxWAVEfmt " "...";'),
    (None, 'if (!memcmp(tag, "IHDR", 4) || !memcmp(tag, "RIFF", 4)) return false;'),
    (None, 'return rl_png_write_rgb24(path, w, h, pixels, stride) && rl_wav_write(path, rate, 2, pcm, n);'),
]
C_COMMENT_OR_LITERAL = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')


def c_without_comments(text):
    """Remove comment text while preserving signatures, literals and line numbers."""
    return C_COMMENT_OR_LITERAL.sub(lambda m: re.sub(r'[^\n]', ' ', m[0]) if m[0].startswith('/') else m[0], text)


INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)


def walk(root):
    """Every regular file under root, recursively, as paths relative to RUNTIME."""
    out = []
    for d, dirs, files in os.walk(root):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(d, f)
            if os.path.isfile(p):
                out.append(os.path.relpath(p, RUNTIME))
    return out


def read(rel):
    with open(os.path.join(RUNTIME, rel), encoding="utf-8", errors="replace") as f:
        return f.read()


def headers_above():
    """Basenames and relift/ paths of every header under cpus/ and guests/."""
    names, paths = set(), set()
    for root in ABOVE:
        for rel in walk(root):
            if rel.endswith(".h"):
                names.add(os.path.basename(rel))
                i = rel.find("include/")
                if i >= 0:
                    paths.add(rel[i + len("include/"):])
    return names, paths


def bad_includes(rel, text, above_names, above_paths, search):
    """Includes of rel that resolve outside search, or that name a header from above."""
    bad, seen = [], 0
    here = os.path.dirname(os.path.join(RUNTIME, rel))
    for m in INCLUDE.finditer(text):
        seen += 1
        kind, name = m.group(1), m.group(2)
        line = text.count("\n", 0, m.start()) + 1
        lowered = name.lower()
        by_name = kind == '"' or "/" not in name
        if "cpus/" in lowered or "guests/" in lowered or name in above_paths or (by_name and os.path.basename(name) in above_names):
            bad.append((line, name, "names a header of a CPU or guest layer"))
            continue
        dirs = ([here] if kind == '"' else []) + search
        found = any(os.path.isfile(os.path.join(d, name)) for d in dirs)
        if not found and (kind == '"' or name.startswith("relift/")):
            bad.append((line, name, "does not resolve inside core"))
    return bad, seen


def load_allow():
    """allow.txt: `path<spaces>rule<spaces>reason`, # comments; returns {(path, rule): reason}."""
    allow, errors = {}, []
    with open(ALLOW, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(None, 2)
            if len(parts) < 3 or not parts[2].strip():
                errors.append(f"allow.txt:{n}: needs a path, a rule and a reason")
                continue
            if parts[1] not in {r[0] for r in DENYLIST + MEDIA_DENYLIST}:
                errors.append(f"allow.txt:{n}: unknown rule `{parts[1]}`")
                continue
            allow[(parts[0], parts[1])] = parts[2]
    return allow, errors


C_ESCAPE = re.compile(r"\\(?:x[0-9a-fA-F]+|[0-7]{1,3}|u[0-9a-fA-F]{4}|U[0-9a-fA-F]{8}|[^\n])")


def hits(rel, text, rules):
    if rel.endswith((".c", ".h", ".cc", ".cpp", ".hpp")):
        text = re.sub(C_TRIVIA, lambda m: C_ESCAPE.sub(lambda e: " " * len(e[0]), m[0])
                      if m[0][0] in "\"'" else m[0], text, flags=re.S)
    out = []
    for name, pattern, _, _ in rules:
        for m in re.finditer(pattern, text):
            line = text.count("\n", 0, m.start()) + 1
            out.append((name, line, m.group(0)))
    return out


# Match the raw observation even when a caller takes its address or wraps it
# in a local helper. Do not match mentions in comments or string literals.
C_TRIVIA = r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\''
AUDIO_QUEUE_USE = re.compile(C_TRIVIA + r'|(?P<query>\brl_audio_queued\b)', re.S)
AUDIO_DROP_SINK = "guests/switch/audren_dsp.c"
AUDIO_DROP_ADMISSION = """if (rl_audio_queued(ar->host) < AR_QUEUE_MAX_FRAMES)
        rl_audio_write(ar->host, pcm, n);
    else
        rl_audio_count_drop(ar->host, n);"""


def audio_queue_uses(text):
    return [m for m in AUDIO_QUEUE_USE.finditer(text) if m.group("query")]


def private_audio_pacing(rel, text):
    uses = audio_queue_uses(text)
    if rel == AUDIO_DROP_SINK:
        # Device admission is not player pacing: it drops excess PCM instead
        # of blocking. Permit exactly this existing observation, not a second
        # call or a change to a waiting loop.
        start = text.find("static void sink_device(")
        end = text.find("\n}", start)
        admission = text.find(AUDIO_DROP_ADMISSION, start, end) if 0 <= start < end else -1
        if len(uses) == 1 and admission >= 0 and uses[0].start() == admission + len("if ("):
            return []
        if not uses:
            return [f"{rel}: stale device-sink audio queue admission exception; remove it"]
    problems = []
    for use in uses:
        line = text.count("\n", 0, use.start()) + 1
        problems.append(f"{rel}:{line}: private audio queue observation; player pacing must use relift/pacing.h")
    return problems


CLOCK = r"\b(?:rl_clock_ns|now_ns)\s*\(\s*\)"
CLOCK_SAMPLE = re.compile(rf"\b(\w+)\s*=\s*{CLOCK}")
C_LVALUE = r"\b[A-Za-z_]\w*(?:\s*(?:->|\.)\s*[A-Za-z_]\w*)*"
ASSIGNMENT = re.compile(rf"(?P<lhs>{C_LVALUE})\s*(?P<op>\+=|=(?!=))\s*(?P<rhs>[^;]+);")
SLEEP = re.compile(r"\b(?:\w*sleep_ns|(?:clock_)?nanosleep|usleep|SDL_DelayNS?)\s*\(([^;]*)\)")


def frame_runner(rel):
    # Most player entry points live under run/. GB's exact player and GX2's
    # presentation frontend predate that layout. Device timers are not players.
    return rel.startswith("guests/") and (
        "/run/" in rel or rel in {"guests/gb/exact/gbmain.c", "guests/wiiu/gx2.c"}
    )


def deadline_sleeps(body):
    """Find same-function deadline arithmetic whose result reaches a sleep."""
    samples = sorted({m.group(1) for m in CLOCK_SAMPLE.finditer(body)})
    before = r"(?:" + "|".join([CLOCK, *(rf"\b{re.escape(name)}\b" for name in samples)]) + r")"
    round_to_period = re.compile(rf"\(\s*{before}\s*-\s*{C_LVALUE}\s*\)\s*/\s*"
                                 r"(?P<period>\w+)\b[^;]*\*\s*(?P=period)\b")
    assignments = list(ASSIGNMENT.finditer(body))
    for index, update in enumerate(assignments):
        lhs = r"\s*".join(map(re.escape, re.findall(r"\w+|->|\.", update["lhs"])))
        deadline = rf"\b{lhs}\b"
        rhs = update["rhs"]
        if not (update["op"] == "+=" or re.match(rf"(?:{deadline}|{before})\s*\+", rhs)
                or round_to_period.search(rhs)):
            continue
        delta = re.compile(rf"{deadline}\s*-\s*{before}")
        waits = set()

        def uses_wait(expr):
            return delta.search(expr) is not None or bool(waits.intersection(re.findall(r"\b\w+\b", expr)))

        # Follow a direct subtraction, a saved delay, or a timespec initializer
        # into the sleep call. A nearby fixed sleep does not make a status read
        # into pacing. This is a source heuristic, not a C parser.
        start = update.end()
        for assign in assignments[index + 1:] + [None]:
            end = assign.start() if assign else len(body)
            if any(uses_wait(m.group(1)) for m in SLEEP.finditer(body, start, end)):
                yield update.start()
                break
            if assign:
                name = assign["lhs"]
                if uses_wait(assign["rhs"]):
                    waits.add(name)
                else:
                    waits.discard(name)
                start = assign.end()


def private_deadline_pacing(rel, text):
    if not frame_runner(rel) or not SLEEP.search(text):
        return []
    code = re.sub(C_TRIVIA, lambda m: re.sub(r"[^\n]", " ", m.group()), text, flags=re.S)
    problems = []
    # File-scope closing braces in the runtime start at column zero.
    start = 0
    for body in re.split(r"(?m)(?<=^)\}", code):
        for pos in deadline_sleeps(body):
            line = text.count("\n", 0, start + pos) + 1
            problems.append(f"{rel}:{line}: private frame deadline; player pacing must use relift/pacing.h")
        start += len(body) + 1
    return problems


def c_body(code, name):
    """Find a named definition with its closing brace at file scope."""
    match = re.search(rf"(?ms)^[A-Za-z_][^\n;{{}}]*\b{name}\s*\([^;{{}}]*\)\s*{{(.*?)^}}", code)
    return match[1] if match else ""


def window_session_owner(text):
    code = re.sub(C_TRIVIA, " ", text, flags=re.S)
    driver = c_body(code, "window_session_run")
    worker = c_body(code, "session_body")
    entry = c_body(code, "rl_window_main_with_code")
    wrapper = c_body(code, "rl_window_main")
    create = r"\bpthread_create\s*\([^;]*\bsession_body\b"
    pump = r"->\s*run\s*\(\s*session_done\b"
    join = r"\bpthread_join\s*\("
    done = r"\b__atomic_store_n\s*\(\s*&\w+->done\s*,\s*true\s*,\s*__ATOMIC_RELEASE\s*\)"
    wake = r"->\s*wake\s*\("
    problems = []
    if not re.search(rf"{create}.*?{pump}.*?{join}", driver, re.S):
        problems.append("window_session_run must create the session thread, pump, then join")
    if not re.search(rf"{done}[^{{}}]*{wake}", worker) or len(re.findall(wake, worker)) != 1:
        problems.append("session_body must publish done before waking the pump")
    if not (re.search(r"\breturn\s+window_session_run\s*\(", entry)
            and re.search(r"\breturn\s+rl_window_main_with_code\s*\(", wrapper)):
        problems.append("the public window entry must delegate to window_session_run")
    if re.search(r"\bpthread_(?:create|join)\s*\(|->\s*run\s*\(", entry + wrapper):
        problems.append("the public window entry must not create, pump or join a session")
    return [f"core/window.c: {problem}" for problem in problems]


def audio_output_owner(text):
    code = re.sub(C_TRIVIA, " ", text, flags=re.S)
    snapshot = c_body(code, "output_capabilities")
    choices = c_body(code, "host_choices")
    query = r"\brl_audio_outputs\b"
    definition = rf"(?m)^static[ \t]+uint32_t[ \t]+{query}(?=\s*\([^;{{}}]*\)\s*{{)"
    uses = re.sub(definition, "", code, count=1)
    problems = []
    if not re.search(rf"{query}\s*\(", snapshot) or len(re.findall(query, uses)) != 1:
        problems.append("only output_capabilities may query rl_audio_outputs")
    capture = re.search(r"\boutput_caps\s+(\w+)\s*=\s*output_capabilities\s*\(", choices)
    if not capture or not all(re.search(rf"\b{capture[1]}\s*\.\s*{field}\b", choices[capture.end():])
                              for field in ("count", "names")):
        problems.append("host_choices must consume the output snapshot's count and names")
    return [f"core/menu.c: {problem}" for problem in problems]


def wasm_scheduled_quit_owner():
    problems = []
    for guest in ("gba", "n64"):
        path = f"host/wasm/{guest}.c"
        code = re.sub(C_TRIVIA, " ", read(path), flags=re.S)
        if re.search(r"\b(?:rl_sched_break|rl_process_exit)\b", code):
            problems.append(f"{path}: the adapter must not break the scheduler or exit directly")
        if not re.search(r"\brl_wasm_scheduled_break\s*\(", c_body(code, "on_frame")):
            problems.append(f"{path}: the frame hook must delegate scheduled quit")
        entry = c_body(code, f"rl_{guest}_main")
        if not re.search(r"\brun\.check\s*=\s*rl_wasm_scheduled_check\s*;", entry):
            problems.append(f"{path}: the run must install the shared quit check")
        if not re.search(r"\brun\.check_user\s*=\s*&stop\s*;", entry):
            problems.append(f"{path}: the run must pass the latched quit state")
    return problems or check_objects(RUNTIME, read)


def main():
    failures = {}
    checks = []

    def check(name, problems):
        checks.append(name)
        if problems:
            failures[name] = problems

    core_files = walk(CORE)
    core_c = [f for f in core_files if f.endswith(".c")]
    core_h = [f for f in core_files if f.endswith(".h")]
    walk_problems = []
    if len(core_c) < 5 or len(core_h) < 2:
        walk_problems.append(f"walked only {len(core_c)} .c and {len(core_h)} .h files under core/")
    if "core/core.h" not in core_files or "core/include/relift/abi_core.h" not in core_files:
        walk_problems.append("core/core.h or core/include/relift/abi_core.h not found")
    if not any(f.startswith("core/tests/") for f in core_files):
        walk_problems.append("the walk did not recurse into core/tests/")
    check("the_walk_reads_the_core", walk_problems)

    above_names, above_paths = headers_above()
    search = [CORE, os.path.join(CORE, "include"), os.path.join(CORE, "tests")]
    inc_problems, seen = [], 0
    for rel in core_files:
        if rel.endswith((".c", ".h")):
            bad, n = bad_includes(rel, read(rel), above_names, above_paths, search)
            seen += n
            inc_problems += [f"{rel}:{line}: #include {name}: {why}" for line, name, why in bad]
    if seen == 0:
        inc_problems.append("presence control: found no #include in core at all")
    if not above_names:
        inc_problems.append("presence control: found no header under cpus/ or guests/")
    rejected = 0
    for root in CONTROLS:
        for rel in walk(root):
            if rel.endswith((".c", ".h")):
                rejected += len(bad_includes(rel, read(rel), above_names, above_paths, search)[0])
    if rejected == 0:
        inc_problems.append("presence control: the include rule rejects nothing in guests/switch or cpus/arm64")
    check("core_includes_nothing_above_it", inc_problems)

    rule_problems = []
    for name, pattern, sample, _ in DENYLIST + MEDIA_DENYLIST:
        if not re.search(pattern, sample):
            rule_problems.append(f"rule `{name}` does not match its own sample {sample!r}")
    check("every_rule_matches_its_sample", rule_problems)

    allow, allow_errors = load_allow()
    used = set()
    word_problems = list(allow_errors)
    for rel in core_files:
        for name, line, word in hits(rel, read(rel), DENYLIST):
            if (rel, name) in allow:
                used.add((rel, name))
                continue
            word_problems.append(f"{rel}:{line}: rule `{name}` matched {word!r}")
    control_hits = 0
    for root in CONTROLS:
        for rel in walk(root):
            if hits(rel, read(rel), DENYLIST):
                control_hits += 1
    if control_hits == 0:
        word_problems.append("presence control: the denylist hits no file under guests/switch or cpus/arm64")
    check("core_spells_no_guest_word", word_problems)

    media_problems = []
    for expected, sample in MEDIA_CONTROLS:
        found = {name for name, _, _ in hits("<control>", c_without_comments(sample), MEDIA_DENYLIST)}
        if found != ({expected} if expected else set()):
            media_problems.append(f"media control {sample!r} expected {expected!r}, got {sorted(found)!r}")
    guest_sources = [rel for rel in walk(GUESTS) if rel.endswith((".c", ".h", ".cc", ".cpp", ".hpp"))]
    if not guest_sources:
        media_problems.append("presence control: no guest C/C++ sources were scanned")
    for rel in guest_sources:
        text = read(rel)
        folded = text.lower()
        if not any(hint in folded for hint in ('png', 'wav', 'riff', '"ihdr"', '"idat"', '"iend"')):
            continue
        for name, line, word in hits(rel, c_without_comments(text), MEDIA_DENYLIST):
            if (rel, name) in allow:
                used.add((rel, name))
                continue
            media_problems.append(f"{rel}:{line}: rule `{name}` matched {word!r}; use the writer in core/")
    check("guests_do_not_encode_capture_formats", media_problems)

    stale = [f"allow.txt: `{p} {r}` matches nothing any more; remove it" for (p, r) in allow if (p, r) not in used]
    check("every_allowance_is_used", stale)

    guest_sources = [rel for rel in walk(GUESTS) if rel.endswith((".c", ".h"))]
    pacing_problems = []
    for rel in guest_sources:
        text = read(rel)
        pacing_problems.extend(private_audio_pacing(rel, text))
        pacing_problems.extend(private_deadline_pacing(rel, text))
    if AUDIO_DROP_SINK not in guest_sources:
        pacing_problems.append(f"presence control: did not walk the known device sink {AUDIO_DROP_SINK}")
    sample = "guests/example/run/player.c"
    if len(private_audio_pacing(sample, "while (rl_audio_queued(out) > 900) rl_sleep_ns(1000000);")) != 1:
        pacing_problems.append("negative control: private player throttle was not rejected")
    if len(private_audio_pacing(sample, "#define backlog rl_audio_queued")) != 1:
        pacing_problems.append("negative control: local audio queue alias was not rejected")
    if private_audio_pacing(sample, '/* use the pacing API, not rl_audio_queued */\n'
                                    'rl_pacing_audio_wait(quit, out, rate);'):
        pacing_problems.append("positive control: a shared pacing caller was rejected")
    pacing_problems.extend(deadline_controls(private_deadline_pacing, read))
    check("guests_use_core_audio_pacing", pacing_problems)
    check("window_session_has_one_owner", window_session_owner(read("core/window.c")))
    check("menu_uses_audio_output_snapshot", audio_output_owner(read("core/menu.c")))
    check("native_ownership", check_ownership(RUNTIME))
    check("wasm_scheduled_quit_has_one_owner", wasm_scheduled_quit_owner())

    for name in checks:
        print(f"{'FAIL' if name in failures else 'ok  '} {name}")
        for p in failures.get(name, []):
            print(f"    {p}")
    print(f"{len(core_files)} core files, {seen} includes, {len(DENYLIST) + len(MEDIA_DENYLIST)} rules, "
          f"{control_hits} control files hit, {len(allow)} allowances; {len(failures)} of {len(checks)} checks failed")
    return 1 if failures else 0


if __name__ == "__main__":
    if sys.argv[1:2] == ['--ownership'] and len(sys.argv) > 2:
        problems = check_ownership(RUNTIME, sys.argv[2:])
        print('\n'.join(problems))
        sys.exit(bool(problems))
    sys.exit(main())
