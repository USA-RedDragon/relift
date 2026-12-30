from ast import literal_eval
from pathlib import Path


def table(name, size):
    words = literal_eval((amdgpu / 'src' / 'lower' / name).read_text(encoding='ascii'))
    if len(words) != size or not all(type(w) is int and 0 <= w < 2**32 for w in words):
        raise ValueError(name)
    return words


if __name__ == '__main__':
    amdgpu = Path(__file__).resolve().parents[1]
    output = amdgpu.parents[1] / 'runtime' / 'guests' / 'orbis' / 'logexp_table.inc'
    data = table('log.in', 3796) + table('exp.in', 4224)
    output.write_text(''.join(
        '    ' + ', '.join(map(str, data[i:i + 8])) + ',\n'
        for i in range(0, len(data), 8)
    ), encoding='ascii')
