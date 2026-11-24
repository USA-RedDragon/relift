#!/bin/sh
# Rebuilds the x86-64 fixture with zig 0.17.1. Run in this directory.
set -e
zig cc -target x86_64-linux-musl -static -nostdlib -Os -g0 -o tiny64 tiny.c
