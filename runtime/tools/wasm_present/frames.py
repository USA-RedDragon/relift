"""Read submit-to-packed-RGBA latency, never frame intervals or FPS."""
import argparse
import json
import math
from pathlib import Path
from statistics import median, quantiles


def _elapsed(rows, scale):
    last = 0
    samples = []
    for begin, end in rows:
        if not (math.isfinite(end) and 0 < begin < end and last <= begin):
            raise ValueError('missing submission, overlapping or invalid frame')
        samples.append((end - begin) / scale)
        last = end
    if not samples:
        raise ValueError('no delivered frames')
    return samples


def native(lines):
    rows = []
    for line in lines:
        if line.startswith('PAN '):
            _, _, begin, end, pipelines = line.split()
            if int(pipelines):
                raise ValueError('pipeline creation in measured window')
            rows.append((int(begin), int(end)))
    return _elapsed(rows, 1_000_000)


def browser(data):
    if data['err'] or data['overlap'] or data['pipelines']:
        raise ValueError('map error, overlapping readbacks or pipeline creation')
    return _elapsed(data['rows'], 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('native_log', type=Path)
    parser.add_argument('browser_json', type=Path)
    args = parser.parse_args()
    log = args.native_log.read_text()
    if 'after events t=0 ' not in log or 'unsupported import' in log:
        raise ValueError('incomplete or trapped guest')
    a, b = native(log.splitlines()), browser(json.loads(args.browser_json.read_text()))
    for label, values in [('native', a), ('browser', b)]:
        p95 = quantiles(values, n=100, method='inclusive')[94]
        print(f'{label}: {len(values)} frames, median {median(values):.4f} ms, p95 {p95:.4f} ms')


if __name__ == '__main__':
    main()
