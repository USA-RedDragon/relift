# Offline Android toolchain pins

This standalone Python 3.10+ tool plans only the reviewed `linux-x86_64` archive set (glibc Linux, not Alpine). It does not detect the host or assume that Google’s `linux` label applies to other architectures. It does not download, extract, install, mirror, record consent, or modify the SDK. It is not wired into the launcher or the release manifest.

From the repository root:

```sh
python3 scripts/ci/android_toolchain_pins.py plan --host linux-x86_64
python3 scripts/ci/android_toolchain_pins.py audit-metadata --host linux-x86_64 \
  --google-xml /path/to/repository2-3.xml --jdk-json /path/to/jdk.json
python3 scripts/ci/android_toolchain_pins.py verify-local --host linux-x86_64 \
  --key ndk /path/to/android-ndk-r28c-linux.zip
```

`plan` identifies the five exact publisher archives, the Google SDK terms and the packages they cover. The license fingerprint is SHA-256 of the XML-parsed license text encoded as UTF-8, not an `sdkmanager` acceptance marker. Show the terms and require the user’s explicit acceptance before any future Google provisioning. A successful audit or file check is not acceptance.

`audit-metadata` compares operator-supplied local [Google repository metadata](https://dl.google.com/android/repository/repository2-3.xml) and the [Adoptium release response](https://api.github.com/repos/adoptium/temurin21-binaries/releases/tags/jdk-21.0.10%2B7) against the fixed pins. It does not authenticate where those snapshots came from. Neither snapshot is packaged here.

`verify-local` streams a local file, checks the pinned size and available digest, and prints JSON only on a match. Adoptium publishes a SHA-256 in the release asset metadata. Google’s snapshot supplies size and SHA-1 only, so matching it yields a `sha256_candidate`, not a trusted download pin. Independently verify the archive’s publisher provenance and local SHA-256 before adding a reviewed pin. A future downloader must use only reviewed SHA-256 pins from trusted configuration, check the downloaded size and SHA-256 before extraction, and never use SHA-1 or an unaudited candidate as a substitute. The plan is not download-ready.
