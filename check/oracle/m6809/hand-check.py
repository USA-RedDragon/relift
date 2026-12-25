#!/usr/bin/env python3
"""Checks the cycle counts of generated cases against the Motorola MC6809 /
MC6809E programming manual (the figures below are the manual's, written down
independently of MAME). Usage: hand-check.py DIR  (DIR from gen.py --step)."""
import json, os, sys

FIXED = {
    "86": 2, "96": 4, "b6": 5, "a6": None, "cc": 3, "bd": 8, "9d": 7, "ad": None, "8d": 7,
    "3d": 11, "12": 2, "39": 5, "3f": 19, "3a": 3, "1d": 2, "1f": 6, "1e": 8, "16": 5,
    "17": 9, "20": 3, "10_ce": 4, "10_3f": 20, "11_3f": 20, "0c": 6, "7c": 7, "4c": 2,
    "8e": 3, "bf": 6, "7e": 4, "0e": 3, "19": 2, "1a": 3, "1c": 3, "10_8e": 4, "81": 2,
    "c3": 4, "93": 6, "bc": 7, "10_83": 5,
}


def indexed_extra(pb):
    if not pb & 0x80:
        return 1
    ind = bool(pb & 0x10)
    lo = pb & 0x0F
    table = {0: 2, 1: 3, 2: 2, 3: 3, 4: 0, 5: 1, 6: 1, 8: 1, 9: 4, 0xB: 4, 0xC: 1, 0xD: 5}
    if ind:
        if lo in (0, 2, 7, 0xA, 0xE):
            return None
        if lo == 0xF:
            return 5
        return table[lo] + {0: 0, 1: 3, 2: 0, 3: 3, 4: 3, 5: 3, 6: 3, 8: 3, 9: 3, 0xB: 3, 0xC: 3, 0xD: 3}[lo]
    if lo in (7, 0xA, 0xE, 0xF):
        return None
    return table[lo]


def pshpul(mask):
    return 5 + sum(2 if mask & b else 0 for b in (0x10, 0x20, 0x40, 0x80)) + sum(1 for b in (1, 2, 4, 8) if mask & b)


def expect(form, c):
    ram = {a: v for a, v in c["initial"]["ram"]}
    pc = c["initial"]["pc"]
    byte = lambda i: ram[(pc + i) & 0xFFFF]
    if form in ("30", "a6", "ad", "6c", "60"):
        pb = byte(1)
        ex = indexed_extra(pb)
        base = {"30": 4, "a6": 4, "ad": 7, "6c": 6, "60": 6}[form]
        return None if ex is None else base + ex
    if form in ("34", "35", "36", "37"):
        return pshpul(byte(1))
    if form == "3b":
        return 15 if ram.get(c["initial"]["s"], 0) & 0x80 else 6
    if form == "10_26":
        z = c["initial"]["cc"] & 4
        return 5 if z else 6
    return FIXED.get(form)


def main(d):
    bad = total = 0
    for form in sorted(set(FIXED) | {"30", "34", "35", "36", "37", "3b", "6c", "60", "10_26"}):
        p = os.path.join(d, form + ".json")
        if not os.path.exists(p):
            continue
        n = m = 0
        for c in json.load(open(p)):
            e = expect(form, c)
            if e is None:
                continue
            n += 1
            if c["ticks"] != e or len(c["cycles"]) != e:
                m += 1
                if m <= 2:
                    print("MISMATCH", form, c["name"], "expected", e, "got ticks", c["ticks"], "log", len(c["cycles"]))
        total += n
        bad += m
        print(f"{form:6s} checked {n:5d} mismatches {m}")
    print(f"total checked {total}, mismatches {bad}")
    sys.exit(1 if bad else 0)


main(sys.argv[1])
