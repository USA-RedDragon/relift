#!/usr/bin/env python3
"""extract.py cemu|decaf LOG: the text a program passed to OSReport, from an emulator's log.

Cemu (Debug > Logging > Coreinit Logging, logflag bit for OSReport/OSConsole) writes one `[OSConsole] text`
line per call. decaf-emu's COSVReport lines carry the text and then a blank line for its newline; a text
continues until the next timestamped line.
"""
import re
import sys


def cemu(lines):
    for l in lines:
        m = re.match(r"\[\d\d:\d\d:\d\d\.\d+\] \[OSConsole\] (.*)$", l)
        if m:
            yield m.group(1) + "\n"


def decaf(lines):
    head = re.compile(r"^\[\d\d:\d\d:\d\d\.\d+ \w+:p\d t\d+\] ")
    cur = None
    for l in lines:
        if head.match(l):
            if cur is not None:
                yield cur
                cur = None
            m = re.match(r".*COSVReport 0: (.*)$", l.rstrip("\n"))
            if m:
                cur = m.group(1) + "\n"
        elif cur is not None:
            cur += l
    if cur is not None:
        yield cur


def main():
    kind, path = sys.argv[1], sys.argv[2]
    lines = open(path, encoding="utf-8", errors="replace").readlines()
    out = "".join(cemu(lines) if kind == "cemu" else decaf(lines))
    if kind == "decaf":
        out = out.replace("\n\n", "\n")
    sys.stdout.write(out)


main()
