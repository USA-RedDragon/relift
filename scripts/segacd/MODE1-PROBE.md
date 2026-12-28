# Sega CD cartridge BIOS probe

Build a native `relift` executable from this revision. On the PC holding the authorized BIOS, run:

```sh
python3 scripts/segacd/mode1_probe.py --relift /path/to/relift /path/to/your/bios
```

The script creates a temporary isolated project, runs the lifted cartridge and Sub firmware, checks the report, and removes the project, private build and disposable save. Do not send firmware, build files or memory dumps. The process reports only the case identifier, verdict and counts. Exit 0 means the case passed, 1 means it failed, and 2 means it was not run. An invocation without a BIOS always reports `not run`.

In a Mode 1 cartridge project, game.disc mounts optional media; the cartridge still boots.

The cartridge does the transfer while Sub reset is asserted, then releases Sub reset, following the [Sega Mega-CD BIOS Manual](https://segaretro.org/images/archive/4/44/20190509114241%21MCDBios.pdf), §4-1 and §4-3. No disc is loaded. The staged loader requires the existing build-time recovery to prove a Sub firmware upload at CPU release. The running Sub CPU executes only ahead-of-time lifted code. The probe does not change the Mode 2 boot path or use any disc security material.

Mode 1 transfers the CD-SYSTEM and the user program separately, then initializes CD-SYSTEM and invokes the user initialization callback (§4-1, §4-3, §5-3). The probe overlays only its authored module on the recovered release image. It transfers that complete image through the four PRG-RAM banks, preserving the recovered bytes above and below the module; unwritten locations retain the model's power-on zero contents. The [public Mode 1 programming guide](https://plutiedev.com/subcpu-in-mode1#loading-a-program-into-the-sub-cpu) describes the bounded transfer and the 128 KiB banking requirement. This does not establish that a particular retail ROM uploads any specific helper beyond the module.

`buram.0x0000` checks BRMINIT with a fresh, unformatted internal save (BIOS Manual §7-1, printed p. 38). It expects carry set, a size of two 4 KiB units, and status 1. Both caller-owned buffers have guards, and the check requires the before-call and completion markers. The authored firmware integration test verifies this plumbing only; it is not BIOS coverage evidence.

If the runner stops before the probe starts, the case remains `not run`. The script prints the stop kind, CPU, and target/site code windows from its temporary local report. To classify an existing local report without rerunning the probe, pass `--stop-report /path/to/report.txt` instead of the BIOS path. Share only the emitted labels. A window label does not mean RAM was accessible or the address was lifted; `unmapped` means outside the listed code windows and `unknown` means the report did not identify the address or CPU.

For several locally owned images, supply the paths together and use `--limit N` to run only the first N. Each run prints the same private verdict and stop labels, followed by aggregate verdict counts. A Sub PRG-RAM stop also labels its target relative to the module, whether a full word at the target was present in the recovered upload, and whether the composed-image analyzer recorded a function start, only an instruction, or neither. Those extra labels require a matching updated `relift` build. They do not print addresses, bytes, filenames, or hashes. A successful process exit without a completed probe is explicitly labeled and is not a pass.

Below the module, the script distinguishes the vector table, BIOS call-table window (BIOS Manual §1-4, printed p. 4), and other PRG-RAM. `target_writer` identifies which sources successfully wrote either byte of the target word after Sub release, including same-value writes. It does not identify the last writer, establish the contents of neighboring words, or account for writes before release. `none` means a trace was collected but no accepted write touched the word; `unavailable` means there is no usable local trace. The transient trace contains source flags rather than PRG-RAM contents and stays in the automatically removed report directory.

For a normal exit without completion, `progress` reports the furthest observed phase: the gate released Sub, the authored module's initialization callback was entered, or the probe published its before-call marker. `Sub not released` requires a valid local trace; without one or a guest marker the phase is `unavailable`. None of these labels implies that the BIOS call returned.
