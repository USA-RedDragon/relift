"""Unreviewed entry points and changes to report guards must trip the inventory."""
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
source = here.parent / 'nvn/nvn_draw.c'
text = source.read_text()
for old, new in [
    ('VK(vkCmdDraw)(g.cb, count, 1, first, instance);',
     'VK(vkCmdDraw)(g.cb, count, 1, first, instance); VK(vkCmdDrawIndirectCount)(g.cb, b, 0, b, 0, 1, 16);'),
    ('VK(vkCmdDispatch)(g.cb, x, y, z);', 'VK(vkCmdDispatch)(g.cb, x, y, z); VK(vkCmdDispatch)(g.cb, x, y, z);'),
    ('if (!graphics_reports(r, mods, !gsc))', 'if (gsc && !graphics_reports(r, mods, !gsc))'),
    ('if (!graphics_reports(r, mods, mi.native))', 'if (false)'),
    ('if (!dispatch_reports(r, m, c0, dims, nssbo, storage_at, &probe))', 'if (false)'),
    ('g.draw_mesh_tasks(g.cb, count, 1, 1);', 'g.draw_mesh_tasks(g.cb, count, 1, 1); g.draw_mesh_tasks(g.cb, count, 1, 1);'),
]:
    assert text.count(old) == 1, old
    result = subprocess.run([sys.executable, str(here / 'audit_nvn_commands.py'), '--draw-stdin'],
                            input=text.replace(old, new), capture_output=True, text=True)
    if result.returncode != 1 or 'nvn_draw.c:' not in result.stderr:
        raise SystemExit(f'missed mutation: {new}: {result.stderr}')
    print('rejected:', new)
