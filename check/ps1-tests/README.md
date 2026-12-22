# PlayStation conformance runner

CI uses [JaCzekanski/ps1-tests `build-158`](https://github.com/JaCzekanski/ps1-tests/releases/tag/build-158).
The tag identifies commit [`5f73d61b27a8d51269b54dde1c456d2d2f7dc865`](https://github.com/JaCzekanski/ps1-tests/tree/5f73d61b27a8d51269b54dde1c456d2d2f7dc865), whose [MIT license](https://github.com/JaCzekanski/ps1-tests/blob/5f73d61b27a8d51269b54dde1c456d2d2f7dc865/LICENSE) permits running and copying the suite. CI verifies the `tests.zip` checksum before unpacking. The archive is not vendored or published as an artifact. Host utilities under `tools/` are not executed.

Run a shard from the repository root with `scripts/ci/ps1-suites.sh 1/8`, changing the numerator for the other shards. Each shard takes every eighth entry from the same sorted program list. Built-in relift device tests may also consume a local checkout via `RELIFT_PS1_TESTS`; that capture-only path is independent of this CI job.

Each program has a 600-vblank limit and a 60-second watchdog. The grader compares the recorded console TTY prefix and 15-bit VRAM pixels; `vram-15bit.png` and `vram-24bit.png` apply only to the corresponding program variants (including DMA). A watchdog is not evidence that all 600 guest vblanks ran. Captureless runs are smoke tests only; several exceptionally large lifts are explicitly skipped. Missing runs, regressions, newly passing programs, and stale expectations fail the job.

When updating the pin, verify the source license and archive checksum again and run all shards on two CPUs. Use `compare.py --write-expected PATH` without an existing expected table to record new results; review every outcome transition against the previous table before committing it. Do not refresh the expected table to hide a regression.
