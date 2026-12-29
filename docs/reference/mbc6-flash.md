# Game Boy MBC6 flash saves

Relift stores MBC6 flash separately from battery SRAM and RTC save files. Game Boy and N64 Transfer Pak sessions use `cartridges/gb/<sha256>/mbc6.flash` under the existing per-user Relift data directory, or the same relative path under the launcher origin's `relift-cartridges` OPFS root. The key hashes the exact supported cartridge bytes before patches or Game Genie: no header rewrite, padding change, or byte swap. The original `.sav`, browser battery, and `.tpk` names and formats are unchanged.

The [pinned Rustyboi payload](https://github.com/USA-RedDragon/rustyboi/blob/f77baeb9facb0356bd09eebaea6a92b03d64cb91/rustyboi-core/src/cartridge/mbc6.rs) is 1,048,833 bytes: 1 MiB main array, 256 hidden bytes, then a lock byte (`0` or `1`). Without a file the two arrays are erased (`FF`) and the lock byte is `0`, independently of the cartridge's mask ROM. Relift leaves an invalid file untouched and reports its path. Only wrong length or an invalid lock byte is detectable; the raw format has no checksum.

One session may save flash for a cartridge at a time. Native ownership uses an OS handle lock, so a crashed process does not leave an active lock. In the browser launcher a cartridge-keyed Web Lock is held until the save worker has completed. A contender runs normally and can modify flash in memory, but cannot publish it and reports the existing save error. A dirty flash payload is published as a whole; a failed write keeps the previous save.

The standalone CLI-generated viewer has a separate IndexedDB backend. It still supports its existing battery saves, but does not open the launcher's shared flash store. MBC6 flash changes are session-only there, and attempted persistence is reported in the viewer's existing cartridge-save error log.
