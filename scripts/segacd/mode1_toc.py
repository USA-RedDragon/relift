"""Probe DRVINIT and CDBTOCREAD with authored cartridge media (Mega-CD BIOS Manual §§3-D, 3-B)."""

import argparse
from pathlib import Path
import shutil

from mode1_calls import SCRATCH, run_group
from mode1_cd_calls import CDBCHK, DRVOPEN, CdProgram

DRVINIT = 0x10
CDBTOCREAD = 0x83


def prepare(project):
    data = b"".join(bytes([sector]) * 2048 for sector in range(165))
    (project / "data.iso").write_bytes(data)
    (project / "left.raw").write_bytes(bytes((1, 0, 0, 0)) * 588 * 92)
    (project / "right.raw").write_bytes(bytes((0, 0, 2, 0)) * 588 * 90)
    (project / "tracks.cue").write_text(
        'FILE "data.iso" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n'
        'FILE "left.raw" BINARY\n TRACK 02 AUDIO\n INDEX 01 00:00:00\n'
        'FILE "right.raw" BINARY\n TRACK 03 AUDIO\n INDEX 01 00:00:00\n', encoding="ascii")
    with (project / "relift.toml").open("a", encoding="utf-8") as manifest:
        manifest.write('disc = "tracks.cue"\n')


def toc_case(selected):
    p = CdProgram()
    p.cd(DRVOPEN)
    p.wait_for_drive()
    p.cd(CDBCHK, carry=False)
    p.setup = DRVOPEN
    p.drive_status(True)
    p.guards(SCRATCH, 2)
    p.store(SCRATCH, 0x01FF)
    if selected == DRVINIT:
        p.start()
    p.cd(DRVINIT, a0=SCRATCH)
    p.wait_for_drive()
    p.cd(CDBCHK, carry=False)
    p.setup = DRVINIT
    p.guards(SCRATCH, 2, verify=True)
    p.emit(0x3438, 0x8038, 0x0242, 0x0F00, 0x0C42, 0x0900, 0x6708, 0x0C42, 0x0400)
    p.branch_on_mismatch()
    if selected == CDBTOCREAD:
        p.start()
    for track, time, kind in ((1, 0x00020001, 0xFF), (2, 0x00041502, 0), (3, 0x00053203, 0)):
        p.cd(CDBTOCREAD, d1=track)
        p.emit(0x0C80, time >> 16, time & 0xFFFF)
        p.branch_on_mismatch()
        p.reg(1, kind, byte=True)
    p.cd(CDBTOCREAD, d1=4)
    p.reg(0, 0, byte=True)
    return p.finish(guarded_backup=False)


def media_main(description, cases, *, stage=prepare, observe=None, frames=300):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("bios", nargs="*", type=Path)
    parser.add_argument("--relift", default="relift")
    parser.add_argument("--timeout", type=int, default=580)
    args = parser.parse_args()
    if args.timeout <= 0:
        return 2
    cli = shutil.which(args.relift)
    return run_group(cases, args.bios or [None], str(Path(cli).resolve()) if cli else None, args.timeout, stage, observe, frames=frames)


if __name__ == "__main__":
    cases = [("DRVINIT", toc_case(DRVINIT)), ("CDBTOCREAD", toc_case(CDBTOCREAD))]
    raise SystemExit(media_main(__doc__, cases))
