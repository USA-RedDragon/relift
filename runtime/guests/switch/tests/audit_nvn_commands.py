"""Review every Vulkan draw/dispatch reference, including extension loaders and recorder aliases.

This is an inventory, not a proof of control flow. The live vertex-store probes exercise the guards.
"""
from collections import Counter
from pathlib import Path
import difflib
import re
import sys

here = Path(__file__).resolve().parent
root = here.parent / 'nvn'
manifest = here / 'nvn_commands.txt'
# Inventory identifier references, not only one call syntax: VK(name), recorder tables, PFNs,
# direct calls and proc-address strings all matter. The extension aliases are loaded in nvn_vk.c.
commands = re.compile(r'vkCmd(?:Draw|Dispatch)\w*|\b(?:draw_indirect_byte_count|draw_mesh_tasks|draw_mesh_indirect(?:_count)?)\b')
tokens = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|\w+|[^\s]', re.S)
counts = Counter()
for path in sorted(root.glob('*.[ch]')):
    source = sys.stdin.read() if path.name == 'nvn_draw.c' and '--draw-stdin' in sys.argv else path.read_text()
    if not commands.search(source):
        continue
    depth = 0
    context = '<file>'
    previous = []
    source = source.replace('\\\n', '')
    for match in tokens.finditer(source):
        token = match[0]
        if token.startswith(('/*', '//')):
            continue
        if token == '{':
            if not depth and previous and previous[-1] == ')':
                # Use only for inventory labels. Unattributed references still count.
                level = 0
                for i in reversed(range(len(previous))):
                    level += (previous[i] == ')') - (previous[i] == '(')
                    if not level:
                        context = previous[i - 1] if i else '<file>'
                        break
            depth += 1
        elif token == '}':
            depth -= 1
            if depth == 0:
                context = '<file>'
        if depth == 0:
            if token in (';', '}'):
                previous.clear()
            else:
                previous.append(token)
        for name in commands.findall(token):
            counts[f'{path.name}:{context} {name}'] += 1
        if path.name == 'nvn_draw.c' and token in ('graphics_reports', 'dispatch_reports') and depth:
            # Pin the entire predicate, not just the presence of a call somewhere in the function.
            condition = source[source.rfind('\n', 0, match.start()) + 1:source.find('\n', match.start())]
            counts[f'{path.name}:{context} {condition.strip()}'] += 1
actual = [f'{key} {n}\n' for key, n in sorted(counts.items())]
if '--print' in sys.argv:
    sys.stdout.writelines(actual)
else:
    expected = manifest.read_text().splitlines(keepends=True)
    if expected != actual:
        sys.stderr.writelines(difflib.unified_diff(expected, actual, 'reviewed', 'found'))
        sys.exit(1)
