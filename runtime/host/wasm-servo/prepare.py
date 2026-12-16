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


def metadata(module):
    types, functions, exports = {}, {}, {}
    imports, wrappers = [], []
    dump = subprocess.run(['wasm-objdump', '-x', module], check=True,
                          text=True, stdout=subprocess.PIPE).stdout
    for line in dump.splitlines():
        if line.startswith('Elem['):
            break
        if match := re.match(r' - type\[(\d+)\] \((.*?)\) -> (.*)', line):
            index, args, results = match.groups()
            types[int(index)] = [signature(args), signature(results)]
        elif match := re.match(r' - func\[(\d+)\] sig=(\d+)', line):
            index, ty = map(int, match.groups())
            functions[index] = types[ty]
            if ' <- ' not in line:
                continue
            namespace, name = line.split(' <- ')[1].strip().rsplit('.', 1)
            if index != len(imports):
                raise ValueError('non-contiguous function imports')
            imports.append([name, *functions[index], namespace])
            symbol = re.sub(r'[^a-zA-Z0-9]', '_', namespace + '__' + name)
            wrappers.append(f'RL_LIFTED(rlw_{symbol}){{return invoke(c,{index});}}\n')
        elif match := re.match(r' - func\[(\d+)\].* -> "([^"]+)"$', line):
            index, name = match.groups()
            exports[name] = [int(index), *functions[int(index)]]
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
