# Sega CD cartridge BIOS probe

Build a native `relift` executable from this revision. On the PC holding the authorized BIOS, run:

```sh
python3 scripts/segacd/mode1_probe.py --relift /path/to/relift /path/to/your/bios
```

The script creates a temporary isolated project, runs the lifted cartridge and Sub firmware, checks the report, and removes the project, private build and disposable save. Do not send firmware, build files or memory dumps. The process reports only the case identifier, verdict and counts. Exit 0 means the case passed, 1 means it failed, and 2 means it was not run. An invocation without a BIOS always reports `not run`.

The cartridge does the transfer while Sub reset is asserted, then releases Sub reset, following the [Sega Mega-CD BIOS Manual](https://segaretro.org/images/archive/4/44/20190509114241%21MCDBios.pdf), §4-1 and §4-3. No disc is loaded. The staged loader requires the existing build-time recovery to prove a Sub firmware upload at CPU release. The running Sub CPU executes only ahead-of-time lifted code. The probe does not change the Mode 2 boot path or use any disc security material.

`buram.0x0000` checks BRMINIT with a fresh, unformatted internal save (BIOS Manual §7-1, printed p. 38). It expects carry set, a size of two 4 KiB units, and status 1. Both caller-owned buffers have guards, and the check requires the before-call and completion markers. The authored firmware integration test verifies this plumbing only; it is not BIOS coverage evidence.

If the runner stops before the probe starts, the case remains `not run`. The script prints the stop kind, CPU, and target/site code windows from its temporary local report. To classify an existing local report without rerunning the probe, pass `--stop-report /path/to/report.txt` instead of the BIOS path. Share only the emitted labels. A window label does not mean RAM was accessible or the address was lifted; `unmapped` means outside the listed code windows and `unknown` means the report did not identify the address or CPU.
