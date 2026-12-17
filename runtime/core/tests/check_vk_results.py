#!/usr/bin/env python3
"""Regression probes, not a source audit: the C type itself must reject raw dispatch."""
import os
from pathlib import Path
import shlex
import subprocess
import sys

core = Path(__file__).resolve().parents[1]
compiler = shlex.split(os.environ.get("CC", "cc"))


def compile_probe(body):
    source = '#include "vkdev.h"\nrlvk_result probe(const rlvk_dev *d) {\n' + body + '\n}\n'
    return subprocess.run(compiler + ['-std=gnu11', '-I', str(core), '-fsyntax-only', '-xc', '-'],
                          input=source, capture_output=True, text=True)


control = compile_probe('return d->vkResetFences(d->device, 0, 0);')
if control.returncode:
    sys.exit(control.stderr)
probes = {
    'parenthesized': 'return (d->vkDeviceWaitIdle)(d->device);',
    'macro': '#define IDLE(dev) ((dev)->vkDeviceWaitIdle)\nreturn IDLE(d)(d->device);',
}
for name in ('QueueSubmit', 'QueueSubmit2', 'WaitForFences', 'QueueWaitIdle',
             'DeviceWaitIdle', 'GetFenceStatus', 'WaitSemaphores', 'WaitForPresentKHR'):
    probes[name] = f'return d->vk{name} != 0;'
failed = False
for label, body in probes.items():
    result = compile_probe(body)
    rejected = result.returncode and 'vk' in result.stderr
    print(label, 'rejected' if rejected else 'UNPROTECTED')
    failed |= not rejected
sys.exit(failed)
