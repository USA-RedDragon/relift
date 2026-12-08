"""Tests nvn_ab.py on recorded CSVs: python3 -I runtime/tools/test_nvn_ab.py

testdata/nvn_ab_aa_fixed_order.csv is an A/A (the flag never engaged) recorded with the old fixed off-then-on order:
the old per-pair iid bootstrap (oot's abcsv.py) gave frame -441 us, 95% [-761, -100], excluding zero. Files named
nvn_ab_aa_*.csv must give an interval containing zero, nvn_ab_spin_*.csv (one arm busy-waits) must exclude it.
"""
import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nvn_ab  # noqa: E402


def main():
    n = 0
    for f in sorted(glob.glob(os.path.join(HERE, "testdata", "nvn_ab_aa_*.csv"))):
        r = nvn_ab.analyse(f, cols=["frame_us"])["cols"]["frame_us"]
        assert not r["excludes_zero"], (f, r)
        n += 1
    for f in sorted(glob.glob(os.path.join(HERE, "testdata", "nvn_ab_spin_*.csv"))):
        res = nvn_ab.analyse(f, cols=["frame_us"])
        r = res["cols"]["frame_us"]
        assert not res["fixed_order"] and r["excludes_zero"] and r["lo"] > 0, (f, r)
        n += 1
    assert n >= 1
    print(f"nvn_ab: {n} recorded CSVs ok")


main()
