"""Reject live input reads or additional snapshot paths in Switch HID publishers."""
from collections import Counter
from pathlib import Path
import re
import sys


# References, not just calls: catch address-taking and macro aliases too.
# A file-wide count would allow an allowed read to move into a publisher.
SITES = {
    "srv_hid_dev.c": {
        "update_locked": ("hid_snapshot",),
        "hid_update_with_hooks": ("rl_input_hid_prepare",),
        "hid_core_activate": ("rl_input_hid_prepare", "hid_snapshot"),
    },
    "hid_priv.h": {None: ("hid_snapshot",)},  # Declaration, not a sampling site.
    "srv_hid_mouse.c": {
        "pick_side": ("pick_side", "m.side", "m.merged_types"),
        "relist_slot": ("rl_mouse_hid_clear",),
        "relist": ("pick_side", "m.merged_types"),
        "update_wanted": ("rl_mouse_hid_request",),
        "read_settings": ("m.side",),
        "drop_nmouse": ("rl_mouse_hid_clear",),
        "init_nmouse": ("pick_side",),
        "hid_set_merged_source_types": ("m.merged_types",),
        "hid_snapshot": ("hid_snapshot", "pick_side", "rl_input_hid_snapshot"),
        # Delivery may reject a stale tick; it must not obtain a new one.
        "hid_nmouse_update": ("rl_mouse_hid_current",),
        "hid_mouse_reset": ("rl_mouse_hid_request",),
    },
    # Keep live wrappers in their own core entry points so rl_ports_eval and
    # its helpers cannot acquire live input even when the HID caller looks pure.
    "ports.c": {
        "rl_ports_read_binding": ("rl_ports_read_binding", "rl_input_sample"),
        "rl_ports_read": ("rl_ports_read", "rl_input_sample"),
        "relift_input": ("relift_input", "rl_ports_read"),
        "relift_mouse_delta": ("relift_mouse_delta", "rl_mouse_take_scaled"),
        "relift_mouse_give_back": ("relift_mouse_give_back", "rl_mouse_give_back"),
        "relift_input_prompt": ("relift_input_prompt", "rl_input_family"),
        "relift_input_family": ("relift_input_family", "rl_input_family"),
    },
}
READS = re.compile(
    r"\b(?:rl_mouse_\w+|relift_(?:mouse\w*|wheel|input(?:_prompt|_family)?|setting_binding_value)"
    r"|rl_input_(?:sample\w*|hid_\w+|family|record_frame)|hid_snapshot|rl_ports_read\w*"
    r"|rl_pad_model_in_use|pick_side)\b|\bm\s*\.\s*(?:side|merged_types)\b|(?:->|\.)\s*pointer\b"
)
TYPES = {"rl_mouse_hid_state", "rl_input_hid_source"}
IGNORED = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)
# The scanned code uses top-level C definitions, with the opening brace either
# on the signature line or the next line. Braces delimit the complete body.
# Keep definition names in their function scope to inventory their references.
DEFINITION = re.compile(r"^\w[\w \t*]*?[ \t*](\w+)\s*\([^;{}]*\)\s*\{", re.M)
BRACE = re.compile(r"[{}]")
TICK_INPUT = re.compile(r"\btick\s*->\s*input\s*$")
PORT_INPUT = re.compile(r"\bs\s*$")


def check(path):
    code = IGNORED.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), path.read_text())
    definitions = {match.end() - 1: match for match in DEFINITION.finditer(code)}
    definition_names = {match.start(1): match[1] for match in definitions.values()}
    sites = Counter((function, name) for function, names in SITES.get(path.name, {}).items() for name in names)
    # Walk brace and reference tokens in source order, entering only file-scope
    # definitions. A reference in the signature precedes the opening brace.
    events = sorted((*BRACE.finditer(code), *READS.finditer(code)), key=lambda m: m.start())
    depth = 0
    function = None
    for match in events:
        name = re.sub(r"\s+", "", match[0])
        if name == "{":
            if depth == 0 and match.start() in definitions:
                function = definitions[match.start()][1]
            depth += 1
            continue
        if name == "}":
            depth -= 1
            if depth == 0:
                function = None
            continue
        if name in TYPES:
            continue
        if name == ".pointer" and TICK_INPUT.search(code, 0, match.start()):
            continue
        if (name == "->pointer" and path.name == "ports.c" and function == "one"
                and PORT_INPUT.search(code, 0, match.start())):
            continue
        # A definition's own name is part of the inventory, but only the
        # actual signature match may claim the site's scope outside its body.
        scope = function if function is not None else definition_names.get(match.start())
        if sites[scope, name]:
            sites[scope, name] -= 1
            continue
        line = code.count("\n", 0, match.start()) + 1
        yield f"{path.name}:{line}: unexpected HID input access: {name} ({scope or 'file scope'})"
    for (scope, name), missing in sites.items():
        if missing:
            yield f"{path.name}: missing HID input site in {scope or 'file scope'}: {name}"


def main():
    root = Path(__file__).resolve().parents[1]
    paths = [*sorted(root.glob("*hid*.[ch]")), root.parents[1] / "core/ports.c"]
    errors = [error for path in paths for error in check(path)]
    if errors:
        sys.exit("\n".join(errors))


if __name__ == "__main__":
    main()
