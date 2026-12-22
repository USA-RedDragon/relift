"""Adapt the generated --target web initializer, leaving the application's import glue intact."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess


def signature(values):
    if values in ('', 'nil'):
        return []
    result = values.strip('()').split(', ')
    if any(t not in ('i32', 'i64', 'externref', 'f32', 'f64') for t in result):
        return None
    return result


def import_symbol(namespace, field):
    if (re.fullmatch(r'[a-zA-Z0-9_]*', namespace) and re.fullmatch(r'[a-zA-Z0-9_]*', field)
            and not namespace.endswith('_') and '__' not in namespace):
        return f'rlw_{namespace}__{field}'
    return f'rlw0_{namespace.encode().hex()}_{field.encode().hex()}'


def function_imports(module):
    data = Path(module).read_bytes()
    if data[:8] != b'\0asm\x01\0\0\0':
        raise ValueError('invalid wasm header')
    pos, end = 8, len(data)

    def byte():
        nonlocal pos
        if pos == end:
            raise ValueError('truncated wasm import section')
        value = data[pos]
        pos += 1
        return value

    def leb(bits=32, signed=False):
        kind = f'{"i" if signed else "u"}{bits}'
        limit = 1 << (bits - signed)
        value = 0
        for shift in range(0, bits, 7):
            if pos == end:
                raise ValueError(f'truncated wasm {kind} LEB128')
            b = byte()
            value |= (b & 127) << shift
            if b & 128:
                continue
            if signed and b & 64:
                value -= 1 << (shift + 7)
            if (-limit if signed else 0) <= value < limit:
                return value
            break
        raise ValueError(f'wasm {kind} LEB128 overflow')

    def name():
        nonlocal pos
        size = leb()
        if size > end - pos:
            raise ValueError('truncated wasm import name')
        value = data[pos:pos + size].decode('utf-8')
        pos += size
        return value

    def valtype():
        if byte() in (0x63, 0x64):
            leb(33, signed=True)

    def limits():
        flags = leb()
        width = 64 if flags & 4 else 32
        leb(width)
        if flags & 1:
            leb(width)

    while pos < end:
        section = byte()
        size = leb()
        section_end = pos + size
        if section_end > end:
            kind = 'import section' if section == 2 else 'section'
            raise ValueError(f'truncated wasm {kind}')
        if section != 2:
            pos = section_end
            continue
        end = section_end
        imports = []
        for _ in range(leb()):
            pair = name(), name()
            kind = byte()
            if kind == 0:
                leb()
                imports.append(pair)
            elif kind == 1:
                valtype()
                limits()
            elif kind == 2:
                limits()
            elif kind == 3:
                valtype()
                byte()
            elif kind == 4:
                byte()
                leb()
            else:
                raise ValueError('unknown wasm import kind')
        if pos != end:
            raise ValueError('invalid wasm import section length')
        return imports
    return []


def metadata(module):
    pairs = function_imports(module)
    types, functions, exports = {}, {}, {}
    imports, wrappers = [], []
    dump = subprocess.run(['wasm-objdump', '-x', module], check=True,
                          encoding='utf-8', stdout=subprocess.PIPE).stdout
    for line in dump.splitlines():
        if line.startswith('Elem['):
            break
        if match := re.match(r' - type\[(\d+)\] \((.*?)\) -> (.*)', line):
            index, args, results = match.groups()
            types[int(index)] = [signature(args), signature(results)]
        elif match := re.match(r' - func\[(\d+)\] sig=(\d+)', line):
            index, ty = map(int, match.groups())
            functions[index] = types[ty]
            if index >= len(pairs):
                continue
            if index != len(imports):
                raise ValueError('non-contiguous function imports')
            namespace, name = pairs[index]
            imports.append([name, *functions[index], namespace])
            symbol = import_symbol(namespace, name)
            wrappers.append(f'RL_LIFTED({symbol}){{return invoke(c,{index});}}\n')
        elif match := re.match(r' - func\[(\d+)\].* -> "([^"]+)"$', line):
            index, name = match.groups()
            exports[name] = [int(index), *functions[int(index)]]
    if len(imports) != len(pairs):
        raise ValueError('function import signatures missing from objdump')
    if not imports or not exports:
        raise ValueError('expected wasm-bindgen function imports and exports')
    for entry in [*imports, *exports.values()]:
        key, args, results = entry[:3]
        if args is None or results is None or max(len(args), len(results)) > 30:
            raise ValueError(f'unsupported host signature: {key}')
    return wrappers, imports, exports


def adapt(glue):
    for start, args, assignment in (
        ('    if (!(module instanceof WebAssembly.Module))', 'imports,module', ';module'),
        ('    if (module_or_path === undefined)', '__wbg_get_imports(memory),module_or_path', ',module'),
    ):
        if glue.count(start) != 1:
            raise ValueError('unrecognized wasm-bindgen initializer')
        pos = glue.index(start)
        end = glue.index('    return __wbg_finalize_init', pos)
        glue = glue[:pos] + f'    const instance=instantiate({args}){assignment}=instance.module;\n' + glue[end:]
    # Servo 0.9's WebIDL predates nullable bind group slots. Preserve indices
    # and supply an empty layout for unused slots. Its older GPU upload APIs
    # also reject shared typed arrays; snapshot only those GPU inputs.
    glue = glue.replace('arg0.createPipelineLayout(arg1)',
        'arg0.createPipelineLayout({...arg1,bindGroupLayouts:Array.from('
        'arg1.bindGroupLayouts,x=>x??arg0.createBindGroupLayout({entries:[]}))})')
    glue = re.sub(r'(arg0\.(?:writeBuffer|writeTexture|uniform\w+|bufferData|bufferSubData|tex\w+)'
                  r'\(.*?getArray\w+FromWasm0\([^()]*\))(?!\.slice)', r'\1.slice()', glue)
    return "import {instantiate} from './bridge.js';\n" + glue


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('module', 'glue', 'output'):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    wrappers, imports, exports = metadata(args.module)
    js = adapt(args.glue.read_text())
    out = args.output
    out.mkdir(parents=True, exist_ok=True)
    (out / 'imp.h').write_text(''.join(wrappers))
    (out / 'types.js').write_text(f'export const imp={json.dumps(imports)},exp={json.dumps(exports)};')
    (out / args.glue.name).write_text(js)
    shutil.copyfile(Path(__file__).with_name('bridge.js'), out / 'bridge.js')


if __name__ == '__main__':
    main()
