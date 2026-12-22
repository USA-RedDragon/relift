#!/usr/bin/env python3
"""Keep this build’s actual compiler commands, not stale directory contents."""
import argparse
import json
from pathlib import Path
import sys


def driver_record(argv):
    parser = argparse.ArgumentParser(description='Record a successfully compiled driver command.')
    parser.add_argument('fragment', type=Path)
    parser.add_argument('directory', type=Path)
    parser.add_argument('source')
    parser.add_argument('output')
    parser.add_argument('arguments', nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    try:
        if (args.arguments[args.arguments.index('-c') + 1] != args.source
                or args.arguments[args.arguments.index('-o') + 1] != args.output
                or not (args.directory / args.output).is_file()):
            raise ValueError('driver input/output does not match a compiled object')
        args.fragment.write_text(json.dumps({'directory': str(args.directory), 'file': args.source,
                                             'output': args.output, 'arguments': args.arguments}) + '\n')
    except (OSError, ValueError, IndexError) as error:
        parser.exit(1, f'clang driver receipt: {error}\n')


def main():
    if sys.argv[1:2] == ['--driver-record']:
        return driver_record(sys.argv[2:])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('fragments', nargs='+', type=Path)
    args = parser.parse_args()
    try:
        records = []
        outputs = set()
        for path in args.fragments:
            record = json.loads(path.read_text().rstrip().removesuffix(','))
            required = ('directory', 'file', 'output', 'arguments')
            if not all(record.get(field) for field in required):
                raise ValueError(f'{path}: incomplete Clang compile record')
            output = (Path(record['directory']) / record['output']).resolve()
            if output in outputs:
                raise ValueError(f'{path}: ambiguous compilation output {output}')
            outputs.add(output)
            records.append(record)
        args.output.write_text(json.dumps(records, indent=2) + '\n')
    except (OSError, ValueError, TypeError) as error:
        parser.exit(1, f'clang compilation database: {error}\n')


if __name__ == '__main__':
    main()
