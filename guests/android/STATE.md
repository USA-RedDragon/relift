# Android

APK files are read (zip container, manifest, resources, native libraries per ABI, DEX files with bounds and checksum checks), and DEX programs build to C with every method lifted by cpus/dalvik and run on the runtime's Java layer (`relift-android`, not wired into `relift build`): all 14 of the Java guest's fixture programs print what the host JVM prints, and the two that start threads print the same under the deterministic scheduler.
