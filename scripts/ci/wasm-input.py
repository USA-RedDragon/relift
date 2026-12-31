"""Reject guest keyboard maps and alternate button paths in the browser hosts."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[2]
paths = [*root.glob('runtime/host/wasm/*.[ch]'),
         root / 'runtime/host/wasm/index.html', *root.glob('launcher/web/*.js'),
         root / 'launcher/src/ui/run_view.rs', root / 'launcher/src/platform/web.rs']
errors = []
for path in paths:
    text = path.read_text()
    for pattern in (r'\b(?:dsKeys|genesisKeys|dsButtons|PadMap|rl_wasm_pad_bits|rl_wasm_touch_mask)\b',
                    r'''["'](?:Key[A-Z]|Digit\d|ShiftRight)["']''', r'\bkey:[a-z0-9_]+',
                    r'\b(?:pad|keys|mask)\s*\|=\s*1\s*<<', r'Key::[A-Z]\b'):
        for m in re.finditer(pattern, text):
            if path.name == 'events.js' or (path.name == 'run_view.rs' and '#[cfg(test)]' in text[:m.start()]):
                continue
            errors.append(f'{path.relative_to(root)}: guest mapping in browser host: {m.group()}')
if (root / 'launcher/src/ui/padmap.rs').exists():
    errors.append('launcher PadMap duplicates the runtime port evaluator')
for folder in ('relift', 'runtime'):
    for path in (root / folder).rglob('*'):
        if path.suffix not in {'.rs', '.h', '.c', '.cc', '.cpp', '.html', '.js'} or 'tests' in path.parts:
            continue
        for match in re.finditer(r'(?:include(?:_(?:bytes|str))!\s*\(\s*|include!\s*\(\s*|#include\s*)[^;\n]*launcher/(?!licenses/)', path.read_text(errors='replace')):
            errors.append(f'{path.relative_to(root)}: launcher source in a runtime artifact: {match.group()}')
if errors:
    sys.exit('\n'.join(errors))
