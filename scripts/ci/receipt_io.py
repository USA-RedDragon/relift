import os
from pathlib import Path
import re

SUITE = re.compile(r"[A-Za-z0-9_.-]+")
CASE = re.compile(r"[A-Za-z0-9_.:-]+")


class Receipt:
    def __init__(self, root, suite, names):
        if not SUITE.fullmatch(suite) or any(not CASE.fullmatch(name) for name in names):
            raise ValueError("invalid suite or test name")
        root = Path(root).resolve(strict=True)
        for i in range(1024):
            stem = root / f"{suite}.{os.getpid()}-{i}"
            try:
                with Path(f"{stem}.plan").open("x", encoding="utf-8", newline="\n") as plan:
                    plan.writelines(f"{name}\n" for name in names)
            except FileExistsError:
                continue
            self.result = Path(f"{stem}.result")
            break
        else:
            raise OSError(f"could not reserve a receipt for {suite}")

    def finish(self, outcomes):
        with self.result.open("x", encoding="utf-8", newline="\n") as result:
            result.writelines(f"{name}\t{status}\n" for name, status in outcomes)
