import re
import sys


def grab(text, name):
    m = re.search(name + r"[^=]*=\s*\{(.*?)\n\s*\};", text, re.S)
    if m is None:
        m = re.search(name + r"[^=]*=\s*\{(.*?)\};", text, re.S)
    body = m.group(1)
    body = re.sub(r"//[^\n]*", "", body)
    return body


def numbers(body):
    out = []
    for tok in re.findall(r"X\((0x[0-9a-fA-F]+)\)|(-?0x[0-9a-fA-F]+|-?\d+)", body):
        if tok[0]:
            out.append(((int(tok[0], 16) | 0x400) << 2))
        else:
            out.append(int(tok[1], 0))
    return out


def emit(name, ctype, values, per):
    lines = ["const %s %s[%d] = {" % (ctype, name, len(values))]
    for i in range(0, len(values), per):
        lines.append("    " + ", ".join(str(v) for v in values[i:i + per]) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    src = sys.argv[1]
    fm = open(src + "/ymfm_fm.ipp").read()
    ssg = open(src + "/ymfm_ssg.cpp").read()
    adp = open(src + "/ymfm_adpcm.cpp").read()
    sin = numbers(grab(fm, "s_sin_table"))
    power = numbers(grab(fm, "s_power_table"))
    inc = numbers(grab(fm, "s_increment_table"))
    det = numbers(grab(fm, "s_detune_adjustment"))
    pm = numbers(grab(fm, "s_lfo_pm_shifts"))
    amp = numbers(grab(ssg, "s_amplitudes"))
    steps = numbers(grab(adp, "s_steps"))
    assert len(sin) == 256 and len(power) == 256 and len(inc) == 64
    assert len(det) == 128 and len(pm) == 64 and len(amp) == 32 and len(steps) == 49
    out = [
        '#include "ym2610_tables.h"',
        "",
        emit("ym2610_sin_table", "uint16_t", sin, 16),
        "",
        emit("ym2610_power_table", "uint16_t", power, 8),
        "",
        emit("ym2610_increment_table", "uint32_t", [v & 0xFFFFFFFF for v in inc], 4),
        "",
        emit("ym2610_detune_table", "uint8_t", det, 16),
        "",
        emit("ym2610_lfo_pm_shifts", "uint8_t", pm, 16),
        "",
        emit("ym2610_ssg_amplitudes", "int16_t", amp, 16),
        "",
        emit("ym2610_adpcm_a_steps", "uint16_t", steps, 16),
        "",
    ]
    sys.stdout.write("\n".join(out))


main()
