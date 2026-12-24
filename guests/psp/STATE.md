# PlayStation Portable

Only the file-format layer exists: relift-psp-formats reads decrypted EBOOT.PBP containers, PARAM.SFO, ELF and PRX modules (module info, exports and imports by NID, both relocation encodings with apply into a flat buffer), and UMD ISO 9660 images or extracted trees behind one API; ~PSP and ~SCE files are rejected by name. No lifting, no runtime and no HLE yet; compressed-relocation addends 0x08/0x18 and the X_HI16/X_J26/X_JAL26 part-2 types are reported as unsupported.
