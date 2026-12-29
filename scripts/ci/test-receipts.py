import argparse
from pathlib import Path
import re
import sys

MAX_BYTES = 4 * 1024 * 1024
NAME = re.compile(r"[A-Za-z0-9_.:\-]+")
INVOCATION = re.compile(r"([A-Za-z0-9_.-]+)\.[0-9]+(?:-[0-9]+)?")


def read_records(path, kind, errors):
    try:
        with path.open("rb") as stream:
            raw = stream.read(MAX_BYTES + 1)
        if len(raw) > MAX_BYTES:
            raise ValueError("oversized receipt")
        body = raw.decode("utf-8").replace("\r\n", "\n")
    except (OSError, ValueError) as exc:
        errors.append(f"{path.name}: cannot read {kind} receipt: {exc}")
        return {}
    records = {}
    lines = body.split("\n")
    if lines.pop():
        tail = body.rsplit("\n", 1)[-1].split("\t", 1)[0]
        errors.append(f"{tail or path.name}: truncated {kind} receipt")
    for line in lines:
        fields = line.split("\t")
        name = fields[0]
        if not NAME.fullmatch(name):
            errors.append(f"{path.name}: invalid test name {name!r}")
        elif name in records:
            errors.append(f"{name}: duplicate {kind}")
        elif kind == "plan" and len(fields) == 1:
            records[name] = "plan"
        elif kind == "result" and len(fields) == 2 and fields[1] in {"pass", "skip", "fail", "error"}:
            records[name] = fields[1]
        else:
            errors.append(f"{name}: malformed {kind} receipt")
    return records


def summarize(directory, optional):
    errors = []
    skipped = []
    ran = 0
    files = {}
    try:
        for path in directory.iterdir():
            if path.suffix in {".plan", ".result"}:
                files.setdefault(path.stem, {})[path.suffix[1:]] = path
    except OSError as exc:
        errors.append(f"{directory}: cannot list receipts: {exc}")
    if not files:
        errors.append("missing receipts")
    for invocation, pair in sorted(files.items()):
        match = INVOCATION.fullmatch(invocation)
        if not match:
            errors.append(f"{invocation}: invalid suite invocation")
            continue
        suite = match[1]
        planned = read_records(pair["plan"], "plan", errors) if "plan" in pair else {}
        result = read_records(pair["result"], "result", errors) if "result" in pair else {}
        if "plan" in pair and not planned:
            errors.append(f"{invocation}: plan contains zero tests")
        if "plan" not in pair and not result:
            errors.append(f"{invocation}: missing plan receipt")
        for name in sorted(result.keys() - planned.keys()):
            errors.append(f"{name}: result without plan ({invocation})")
        for name in planned:
            status = result.get(name)
            if status is None:
                why = "planned, no result" if "result" in pair else "missing result receipt"
                errors.append(f"{name}: {why} ({invocation})")
            elif status == "skip":
                skipped.append((invocation, name))
                if (suite, name) not in optional:
                    errors.append(f"{name}: skip is not optional ({invocation})")
            elif status == "pass":
                ran += 1
            else:
                errors.append(f"{name}: {status} ({invocation})")
    if not ran:
        errors.append("no tests ran")
    return ran, skipped, errors


def read_optional(path):
    if path is None:
        return set()
    result = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        suite, name = line.split("\t")
        if not NAME.fullmatch(suite) or not NAME.fullmatch(name) or (suite, name) in result:
            raise ValueError(f"invalid optional entry: {line!r}")
        result.add((suite, name))
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path)
    parser.add_argument("--optional", type=Path)
    args = parser.parse_args()
    try:
        optional = read_optional(args.optional)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    ran, skipped, errors = summarize(args.directory, optional)
    for invocation, name in skipped:
        print(f"not run: {invocation}\t{name}")
    for error in errors:
        print(f"test receipts: {error}", file=sys.stderr)
    print(f"test receipts: {ran} ran, {len(skipped)} skipped")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
