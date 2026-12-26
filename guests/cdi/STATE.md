# CD-i

relift reads Philips CD-i discs (Green Book sectors, the disc label, path table and directory records over raw 2352, stripped 2336 and cooked 2048-byte images) and OS-9/68K modules with header parity and CRC checks. The SCC68070 CPU frontend exists in `cpus/m68k`, but there is no CD-i guest or runtime yet.
