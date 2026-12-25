/// Part of relift, MIT licensed: the disassembler classes MAME's V810 core
/// names, empty, since the stepper never disassembles.
#ifndef RELIFT_MAME_SHIM_V810DASM_H
#define RELIFT_MAME_SHIM_V810DASM_H

class v810_disassembler : public util::disasm_interface {};
class nintendo_nvc_disassembler : public v810_disassembler {};

#endif
