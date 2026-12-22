"""Unreviewed entry points and changes to report guards must trip the inventory."""
from pathlib import Path
import re
import subprocess
import sys

here = Path(__file__).resolve().parent
source = here.parent / 'nvn/nvn_draw.c'
text = source.read_text()
subprocess.run([sys.executable, str(here / 'audit_nvn_commands.py')], check=True)
for old, new in [
    ('VK(vkCmdDraw)(g.cb, count, 1, first, instance);',
     'VK(vkCmdDraw)(g.cb, count, 1, first, instance); VK(vkCmdDrawIndirectCount)(g.cb, b, 0, b, 0, 1, 16);'),
    ('VK(vkCmdDraw)(g.cb, 4, 1, 0, 0);',
     'VK(vkCmdDraw)(g.cb, 4, 1, 0, 0); VK(vkCmdDraw)(g.cb, 4, 1, 0, 0);'),
    ('VK(vkCmdDispatch)(g.cb, x, y, z);', 'VK(vkCmdDispatch)(g.cb, x, y, z); VK(vkCmdDispatch)(g.cb, x, y, z);'),
    ('if (!graphics_reports(r, mods, !gsc))', 'if (gsc && !graphics_reports(r, mods, !gsc))'),
    ('if (!graphics_reports(r, mods, mi.native))', 'if (false)'),
    ('if (!dispatch_reports(r, m, c0, dims, nssbo, storage_at, &probe))', 'if (false)'),
    ('g.draw_mesh_tasks(g.cb, grid.width, grid.height, grid.depth);',
     'g.draw_mesh_tasks(g.cb, grid.width, grid.height, grid.depth); g.draw_mesh_tasks(g.cb, 1, 1, 1);'),
]:
    assert text.count(old) == 1, old
    result = subprocess.run([sys.executable, str(here / 'audit_nvn_commands.py'), '--draw-stdin'],
                            input=text.replace(old, new), capture_output=True, text=True)
    if result.returncode != 1 or 'nvn_draw.c:' not in result.stderr:
        raise SystemExit(f'missed mutation: {new}: {result.stderr}')
    print('rejected:', new)

for name, stage in [('draw_mesh_native', 'stage_mesh'), ('draw_mesh_compute', 'stage_mesh'),
                    ('cuda_dispatch_inner', 'stage_dispatch')]:
    body = text.split(f'int {name}(', 1)[1].split('\n}', 1)[0]
    allocate = body.index('nvn_mirror_written_pages_address()')
    sync = body.index(f'nvn_vk_stage(r, {stage},')
    assert allocate < sync, f'{name}: first bitmap allocation must precede the staging sync'
    assert body.count('nvn_mirror_written_pages_address()') == 1, name

bindings = list(re.finditer(r'^[ \t]+[^\n]*\bbind_pools\([^\n]*$', text, re.MULTILINE))
assert bindings, 'no pool descriptor bind sites found'
for match in bindings:
    site = match[0].strip()
    assert site.startswith('if (!bind_pools('), f'unchecked required descriptor bind: {site}'
    assert text[match.end():].lstrip().startswith('return nvn_vk_stop('), f'pool bind failure does not stop: {site}'
