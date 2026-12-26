//! `relift-cpu-ppc-gen`: generates the PowerPC decode table and lifting
//! templates from `cpus/ppc/sail/prelude.sail` and `power.sail` (the
//! rems-project Sail POWER model, ported) on the shared Sail frontend
//! (`relift-sail`). Run it only to regenerate; builds use the committed
//! output.
//!
//! ```text
//! relift-cpu-ppc-gen gen SAIL_LIB MODEL_DIR decode|lift > OUT
//! relift-cpu-ppc-gen try SAIL_LIB MODEL_DIR NAME...
//! ```
//!
//! `SAIL_LIB` is the `lib` directory `cpus/arm64/gen/fetch-sail.sh`
//! downloads; `MODEL_DIR` is `cpus/ppc/sail`.

mod cut;

use std::collections::HashMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::Ppc;

/// The model files, in load order.
const FILES: &[&str] = &[
    "prelude.sail",
    "power.sail",
    "ext.sail",
    "fp.sail",
    "paired.sail",
    "system.sail",
    "streams.sail",
    "vmx.sail",
    "vmxfp.sail",
    "vmx128.sail",
];

/// The decode group the generator builds from the model's `decode` clauses.
const GROUP: &str = "__DecodePPC";

/// Every AST constructor the model decodes, with the encoding name of each
/// of its decode clauses in order, its template class and whether only
/// Xenon has it (64-bit instructions, and the FPU instructions the 750
/// lacks).
const FORMS: &[(&str, &[&str], &str, bool)] = &[
    ("B", &["B"], "branch", false),
    ("Bc", &["Bc"], "branch", false),
    ("Bclr", &["Bclr"], "branch", false),
    ("Bcctr", &["Bcctr"], "branch", false),
    ("Crand", &["Crand"], "cr", false),
    ("Crnand", &["Crnand"], "cr", false),
    ("Cror", &["Cror"], "cr", false),
    ("Crxor", &["Crxor"], "cr", false),
    ("Crnor", &["Crnor"], "cr", false),
    ("Creqv", &["Creqv"], "cr", false),
    ("Crandc", &["Crandc"], "cr", false),
    ("Crorc", &["Crorc"], "cr", false),
    ("Mcrf", &["Mcrf"], "cr", false),
    ("Sc", &["Sc"], "system", false),
    ("Mfmsr", &["Mfmsr"], "system", false),
    ("Mtmsr", &["Mtmsr"], "system", false),
    ("Rfi", &["Rfi"], "system", false),
    ("Mtsr", &["Mtsr"], "system", false),
    ("Mfsr", &["Mfsr"], "system", false),
    ("Mtsrin", &["Mtsrin"], "system", false),
    ("Mfsrin", &["Mfsrin"], "system", false),
    ("Dcbi", &["Dcbi"], "system", false),
    ("Tlbie", &["Tlbie"], "system", false),
    ("Tlbsync", &["Tlbsync"], "system", false),
    ("Dcbzl", &["Dcbzl"], "system", false),
    ("Lbz", &["Lbz"], "ldst", false),
    ("Lbzu", &["Lbzu"], "ldst", false),
    ("Lbzx", &["Lbzx"], "ldst", false),
    ("Lbzux", &["Lbzux"], "ldst", false),
    ("Lhz", &["Lhz"], "ldst", false),
    ("Lhzu", &["Lhzu"], "ldst", false),
    ("Lhzx", &["Lhzx"], "ldst", false),
    ("Lha", &["Lha"], "ldst", false),
    ("Lhau", &["Lhau"], "ldst", false),
    ("Lhax", &["Lhax"], "ldst", false),
    ("Lwz", &["Lwz"], "ldst", false),
    ("Lwzu", &["Lwzu"], "ldst", false),
    ("Lwzx", &["Lwzx"], "ldst", false),
    ("Lwzux", &["Lwzux"], "ldst", false),
    ("Lwa", &["Lwa"], "ldst", true),
    ("Lwax", &["Lwax"], "ldst", true),
    ("Ld", &["Ld"], "ldst", true),
    ("Ldu", &["Ldu"], "ldst", true),
    ("Ldx", &["Ldx"], "ldst", true),
    ("Stb", &["Stb"], "ldst", false),
    ("Stbu", &["Stbu"], "ldst", false),
    ("Stbx", &["Stbx"], "ldst", false),
    ("Stbux", &["Stbux"], "ldst", false),
    ("Sth", &["Sth"], "ldst", false),
    ("Sthu", &["Sthu"], "ldst", false),
    ("Sthx", &["Sthx"], "ldst", false),
    ("Stw", &["Stw"], "ldst", false),
    ("Stwu", &["Stwu"], "ldst", false),
    ("Stwx", &["Stwx"], "ldst", false),
    ("Stwux", &["Stwux"], "ldst", false),
    ("Std", &["Std"], "ldst", true),
    ("Stdu", &["Stdu"], "ldst", true),
    ("Stdx", &["Stdx"], "ldst", true),
    ("Stdux", &["Stdux"], "ldst", true),
    ("Addi", &["Addi"], "int", false),
    ("Addis", &["Addis"], "int", false),
    ("Add", &["Add"], "int", false),
    ("Addc", &["Addc"], "int", false),
    ("Adde", &["Adde"], "int", false),
    ("Addic", &["Addic"], "int", false),
    ("AddicDot", &["AddicDot"], "int", false),
    ("Subf", &["Subf"], "int", false),
    ("Subfc", &["Subfc"], "int", false),
    ("Subfe", &["Subfe"], "int", false),
    ("Subfic", &["Subfic"], "int", false),
    ("Neg", &["Neg"], "int", false),
    ("Mulli", &["Mulli"], "int", false),
    ("Mullw", &["Mullw"], "int", false),
    ("Mulhw", &["Mulhw"], "int", false),
    ("Mulhwu", &["Mulhwu"], "int", false),
    ("Mulld", &["Mulld"], "int", true),
    ("Mulhd", &["Mulhd"], "int", true),
    ("Mulhdu", &["Mulhdu"], "int", true),
    ("Divw", &["Divw"], "int", false),
    ("Divwu", &["Divwu"], "int", false),
    ("Divd", &["Divd"], "int", true),
    ("Divdu", &["Divdu"], "int", true),
    ("Cmp", &["Cmp"], "int", false),
    ("Cmpi", &["Cmpi"], "int", false),
    ("Cmpl", &["Cmpl"], "int", false),
    ("Cmpli", &["Cmpli"], "int", false),
    ("Andi", &["Andi"], "int", false),
    ("Andis", &["Andis"], "int", false),
    ("Ori", &["Ori"], "int", false),
    ("Oris", &["Oris"], "int", false),
    ("Xori", &["Xori"], "int", false),
    ("Xoris", &["Xoris"], "int", false),
    ("And", &["And"], "int", false),
    ("Andc", &["Andc"], "int", false),
    ("Or", &["Or"], "int", false),
    ("Orc", &["Orc"], "int", false),
    ("Xor", &["Xor"], "int", false),
    ("Nor", &["Nor"], "int", false),
    ("Nand", &["Nand"], "int", false),
    ("Eqv", &["Eqv"], "int", false),
    ("Extsb", &["Extsb"], "int", false),
    ("Extsh", &["Extsh"], "int", false),
    ("Extsw", &["Extsw"], "int", true),
    ("Cntlzw", &["Cntlzw"], "int", false),
    ("Cntlzd", &["Cntlzd"], "int", true),
    ("Rlwinm", &["Rlwinm"], "int", false),
    ("Rlwimi", &["Rlwimi"], "int", false),
    ("Rlwnm", &["Rlwnm"], "int", false),
    ("Rldicl", &["Rldicl"], "int", true),
    ("Rldicr", &["Rldicr"], "int", true),
    ("Rldic", &["Rldic"], "int", true),
    ("Rldimi", &["Rldimi"], "int", true),
    ("Slw", &["Slw"], "int", false),
    ("Srw", &["Srw"], "int", false),
    ("Srawi", &["Srawi"], "int", false),
    ("Sraw", &["Sraw"], "int", false),
    ("Sld", &["Sld"], "int", true),
    ("Srd", &["Srd"], "int", true),
    ("Srad", &["Srad"], "int", true),
    ("Sradi", &["Sradi"], "int", true),
    ("Mfspr", &["Mfspr"], "system", false),
    ("Mtspr", &["Mtspr"], "system", false),
    ("Mfcr", &["Mfcr"], "system", false),
    ("Mtcrf", &["Mtcrf"], "system", false),
    ("Addme", &["Addme"], "int", false),
    ("Subfme", &["Subfme"], "int", false),
    ("Addze", &["Addze"], "int", false),
    ("Subfze", &["Subfze"], "int", false),
    ("Lhzux", &["Lhzux"], "ldst", false),
    ("Lhaux", &["Lhaux"], "ldst", false),
    ("Lwaux", &["Lwaux"], "ldst", true),
    ("Ldux", &["Ldux"], "ldst", true),
    ("Sthux", &["Sthux"], "ldst", false),
    ("Lhbrx", &["Lhbrx"], "ldst", false),
    ("Lwbrx", &["Lwbrx"], "ldst", false),
    ("Ldbrx", &["Ldbrx"], "ldst", true),
    ("Sthbrx", &["Sthbrx"], "ldst", false),
    ("Stwbrx", &["Stwbrx"], "ldst", false),
    ("Stdbrx", &["Stdbrx"], "ldst", true),
    ("Lmw", &["Lmw"], "ldst", false),
    ("Stmw", &["Stmw"], "ldst", false),
    ("Lswi", &["Lswi"], "ldst", false),
    ("Stswi", &["Stswi"], "ldst", false),
    ("Lswx", &["Lswx"], "ldst", false),
    ("Stswx", &["Stswx"], "ldst", false),
    ("Lwarx", &["Lwarx"], "atomic", false),
    ("Stwcx", &["Stwcx"], "atomic", false),
    ("Ldarx", &["Ldarx"], "atomic", true),
    ("Stdcx", &["Stdcx"], "atomic", true),
    ("Mcrxr", &["Mcrxr"], "system", false),
    ("Mtocrf", &["Mtocrf"], "system", false),
    ("Mfocrf", &["Mfocrf"], "system", false),
    ("Rldcl", &["Rldcl"], "int", true),
    ("Rldcr", &["Rldcr"], "int", true),
    ("Sync", &["Sync"], "system", false),
    ("Dcbf", &["Dcbf"], "system", false),
    ("Dcbst", &["Dcbst"], "system", false),
    ("Dcbt", &["Dcbt"], "system", false),
    ("Dcbtst", &["Dcbtst"], "system", false),
    ("Icbi", &["Icbi"], "system", false),
    ("Tw", &["Tw"], "trap", false),
    ("Twi", &["Twi"], "trap", false),
    ("Td", &["Td"], "trap", true),
    ("Tdi", &["Tdi"], "trap", true),
    ("Eieio", &["Eieio"], "system", false),
    ("Isync", &["Isync"], "system", false),
    ("Dcbz", &["Dcbz"], "system", false),
    ("Mftb", &["Mftb"], "system", false),
    ("Dst", &["Dst"], "stream", false),
    ("Dstst", &["Dstst"], "stream", false),
    ("Dss", &["Dss"], "stream", false),
    ("Lfs", &["Lfs", "Lfsu"], "fpldst", false),
    ("Lfd", &["Lfd", "Lfdu"], "fpldst", false),
    ("Stfs", &["Stfs", "Stfsu"], "fpldst", false),
    ("Stfd", &["Stfd", "Stfdu"], "fpldst", false),
    (
        "FpLoadX",
        &["Lfsx", "Lfsux", "Lfdx", "Lfdux"],
        "fpldst",
        false,
    ),
    (
        "FpStoreX",
        &["Stfsx", "Stfsux", "Stfdx", "Stfdux"],
        "fpldst",
        false,
    ),
    ("Stfiwx", &["Stfiwx"], "fpldst", false),
    ("Fadd", &["Fadd", "Fadds"], "fp", false),
    ("Fsub", &["Fsub", "Fsubs"], "fp", false),
    ("Fmul", &["Fmul", "Fmuls"], "fp", false),
    ("Fdiv", &["Fdiv", "Fdivs"], "fp", false),
    ("Fsqrt", &["Fsqrt", "Fsqrts"], "fp", true),
    ("Fmadd", &["Fmadd", "Fmadds"], "fp", false),
    ("Fsel", &["Fsel"], "fp", false),
    ("Fres", &["Fres"], "fp", false),
    ("Frsqrte", &["Frsqrte"], "fp", false),
    ("Frsp", &["Frsp"], "fp", false),
    ("Fctiw", &["Fctiw", "Fctiwz"], "fp", false),
    ("Fctid", &["Fctid", "Fctidz"], "fp", true),
    ("Fcfid", &["Fcfid"], "fp", true),
    ("Fcmp", &["Fcmpu", "Fcmpo"], "fp", false),
    ("Fmove", &["Fmr", "Fneg", "Fabs", "Fnabs"], "fp", false),
    ("Mffs", &["Mffs"], "fp", false),
    ("Mcrfs", &["Mcrfs"], "fp", false),
    ("Mtfsfi", &["Mtfsfi"], "fp", false),
    ("Mtfsf", &["Mtfsf"], "fp", false),
    ("Mtfsb", &["Mtfsb1", "Mtfsb0"], "fp", false),
    ("PsAddSub", &["PsSub", "PsAdd"], "ps", false),
    ("PsMul", &["PsMul"], "ps", false),
    ("PsMulScalar", &["PsMuls0", "PsMuls1"], "ps", false),
    ("PsDiv", &["PsDiv"], "ps", false),
    (
        "PsMulAdd",
        &["PsMsub", "PsMadd", "PsNmsub", "PsNmadd"],
        "ps",
        false,
    ),
    ("PsMulAddScalar", &["PsMadds0", "PsMadds1"], "ps", false),
    ("PsSum", &["PsSum0", "PsSum1"], "ps", false),
    ("PsRes", &["PsRes"], "ps", false),
    ("PsRsqrte", &["PsRsqrte"], "ps", false),
    ("PsMove", &["PsNeg", "PsMr", "PsNabs", "PsAbs"], "ps", false),
    (
        "PsMerge",
        &["PsMerge00", "PsMerge01", "PsMerge10", "PsMerge11"],
        "ps",
        false,
    ),
    ("PsSel", &["PsSel"], "ps", false),
    (
        "PsCmp",
        &["PsCmpu0", "PsCmpo0", "PsCmpu1", "PsCmpo1"],
        "ps",
        false,
    ),
    ("PsqL", &["PsqL", "PsqLu"], "psldst", false),
    ("PsqSt", &["PsqSt", "PsqStu"], "psldst", false),
    ("PsqLx", &["PsqLx", "PsqLux"], "psldst", false),
    ("PsqStx", &["PsqStx", "PsqStux"], "psldst", false),
    (
        "VArith",
        &[
            "Vaddubm", "Vadduhm", "Vadduwm", "Vsububm", "Vsubuhm", "Vsubuwm", "Vaddubs", "Vadduhs",
            "Vadduws", "Vaddsbs", "Vaddshs", "Vaddsws", "Vsububs", "Vsubuhs", "Vsubuws", "Vsubsbs",
            "Vsubshs", "Vsubsws", "Vaddcuw", "Vsubcuw", "Vavgub", "Vavguh", "Vavguw", "Vavgsb",
            "Vavgsh", "Vavgsw", "Vmaxub", "Vmaxuh", "Vmaxuw", "Vmaxsb", "Vmaxsh", "Vmaxsw",
            "Vminub", "Vminuh", "Vminuw", "Vminsb", "Vminsh", "Vminsw", "Vslb", "Vslh", "Vslw",
            "Vsrb", "Vsrh", "Vsrw", "Vsrab", "Vsrah", "Vsraw", "Vrlb", "Vrlh", "Vrlw",
        ],
        "vmx",
        true,
    ),
    (
        "VCmpInt",
        &[
            "Vcmpequb", "Vcmpequh", "Vcmpequw", "Vcmpgtub", "Vcmpgtuh", "Vcmpgtuw", "Vcmpgtsb",
            "Vcmpgtsh", "Vcmpgtsw",
        ],
        "vmx",
        true,
    ),
    (
        "VLogical",
        &["Vand", "Vandc", "Vor", "Vxor", "Vnor"],
        "vmx",
        true,
    ),
    ("VShiftAll", &["Vsl", "Vsr", "Vslo", "Vsro"], "vmx", true),
    (
        "VMerge",
        &["Vmrghb", "Vmrghh", "Vmrghw", "Vmrglb", "Vmrglh", "Vmrglw"],
        "vmx",
        true,
    ),
    ("VSplat", &["Vspltb", "Vsplth", "Vspltw"], "vmx", true),
    (
        "VSplatImm",
        &["Vspltisb", "Vspltish", "Vspltisw"],
        "vmx",
        true,
    ),
    ("VPerm", &["Vperm"], "vmx", true),
    ("VSel", &["Vsel"], "vmx", true),
    ("VSldoi", &["Vsldoi"], "vmx", true),
    (
        "VPack",
        &[
            "Vpkuhum", "Vpkuwum", "Vpkuhus", "Vpkuwus", "Vpkshss", "Vpkswss", "Vpkshus", "Vpkswus",
        ],
        "vmx",
        true,
    ),
    ("VPkpx", &["Vpkpx"], "vmx", true),
    (
        "VUnpack",
        &["Vupkhsb", "Vupkhsh", "Vupklsb", "Vupklsh"],
        "vmx",
        true,
    ),
    ("VUnpackPx", &["Vupkhpx", "Vupklpx"], "vmx", true),
    (
        "VMulEO",
        &[
            "Vmuleub", "Vmuleuh", "Vmulesb", "Vmulesh", "Vmuloub", "Vmulouh", "Vmulosb", "Vmulosh",
        ],
        "vmx",
        true,
    ),
    (
        "VMulHalf",
        &["Vmhaddshs", "Vmhraddshs", "Vmladduhm"],
        "vmx",
        true,
    ),
    (
        "VMsum",
        &[
            "Vmsumubm", "Vmsummbm", "Vmsumuhm", "Vmsumuhs", "Vmsumshm", "Vmsumshs",
        ],
        "vmx",
        true,
    ),
    ("VSum4", &["Vsum4ubs", "Vsum4sbs", "Vsum4shs"], "vmx", true),
    ("VSumWords", &["Vsum2sws", "Vsumsws"], "vmx", true),
    (
        "VFArithOp",
        &["Vaddfp", "Vsubfp", "Vmaddfp", "Vnmsubfp"],
        "vmxfp",
        true,
    ),
    ("VFMaxMin", &["Vmaxfp", "Vminfp"], "vmxfp", true),
    (
        "VFRoundOp",
        &["Vrfin", "Vrfiz", "Vrfip", "Vrfim"],
        "vmxfp",
        true,
    ),
    (
        "VFEstOp",
        &["Vrefp", "Vrsqrtefp", "Vlogefp", "Vexptefp"],
        "vmxfp",
        true,
    ),
    ("VFFromIntOp", &["Vcfsx", "Vcfux"], "vmxfp", true),
    ("VFToIntOp", &["Vctsxs", "Vctuxs"], "vmxfp", true),
    (
        "VFCmpOp",
        &["Vcmpeqfp", "Vcmpgefp", "Vcmpgtfp", "Vcmpbfp"],
        "vmxfp",
        true,
    ),
    (
        "V128Fp",
        &[
            "Vaddfp128",
            "Vsubfp128",
            "Vmulfp128",
            "Vmaddfp128",
            "Vmaddcfp128",
            "Vnmsubfp128",
            "Vmsum3fp128",
            "Vmsum4fp128",
        ],
        "vmx128",
        true,
    ),
    (
        "V128Logic",
        &[
            "Vand128", "Vandc128", "Vor128", "Vxor128", "Vnor128", "Vsel128", "Vslo128", "Vsro128",
        ],
        "vmx128",
        true,
    ),
    (
        "V128Pack",
        &[
            "Vpkshss128",
            "Vpkshus128",
            "Vpkswss128",
            "Vpkswus128",
            "Vpkuhum128",
            "Vpkuhus128",
            "Vpkuwum128",
            "Vpkuwus128",
        ],
        "vmx128",
        true,
    ),
    ("V128Perm", &["Vperm128"], "vmx128", true),
    (
        "V128Shift",
        &["Vrlw128", "Vslw128", "Vsraw128", "Vsrw128"],
        "vmx128",
        true,
    ),
    (
        "V128Word",
        &["Vmaxfp128", "Vminfp128", "Vmrghw128", "Vmrglw128"],
        "vmx128",
        true,
    ),
    (
        "V128Unpack",
        &["Vupkhsb128", "Vupkhsh128", "Vupklsb128", "Vupklsh128"],
        "vmx128",
        true,
    ),
    (
        "V128Cmp",
        &[
            "Vcmpeqfp128",
            "Vcmpgefp128",
            "Vcmpgtfp128",
            "Vcmpbfp128",
            "Vcmpequw128",
        ],
        "vmx128",
        true,
    ),
    (
        "V128Unary",
        &[
            "Vcfpsxws128",
            "Vcfpuxws128",
            "Vcsxwfp128",
            "Vcuxwfp128",
            "Vrfim128",
            "Vrfin128",
            "Vrfip128",
            "Vrfiz128",
            "Vrefp128",
            "Vrsqrtefp128",
            "Vexptefp128",
            "Vlogefp128",
            "Vspltw128",
            "Vspltisw128",
        ],
        "vmx128",
        true,
    ),
    ("V128Upkd3d", &["Vupkd3d128"], "vmx128", true),
    ("V128Pkd3d", &["Vpkd3d128"], "vmx128", true),
    ("V128Rlimi", &["Vrlimi128"], "vmx128", true),
    ("V128Permwi", &["Vpermwi128"], "vmx128", true),
    ("V128Sldoi", &["Vsldoi128"], "vmx128", true),
    (
        "V128Load",
        &[
            "Lvsl128", "Lvsr128", "Lvewx128", "Lvx128", "Lvxl128", "Lvlx128", "Lvrx128",
            "Lvlxl128", "Lvrxl128",
        ],
        "vmx128ldst",
        true,
    ),
    (
        "V128Store",
        &[
            "Stvewx128",
            "Stvx128",
            "Stvxl128",
            "Stvlx128",
            "Stvrx128",
            "Stvlxl128",
            "Stvrxl128",
        ],
        "vmx128ldst",
        true,
    ),
    ("Mfvscr", &["Mfvscr"], "vmx", true),
    ("Mtvscr", &["Mtvscr"], "vmx", true),
    (
        "VLoad",
        &[
            "Lvx", "Lvxl", "Lvebx", "Lvehx", "Lvewx", "Lvsl", "Lvsr", "Lvlx", "Lvlxl", "Lvrx",
            "Lvrxl",
        ],
        "vmxldst",
        true,
    ),
    (
        "VStore",
        &[
            "Stvx", "Stvxl", "Stvebx", "Stvehx", "Stvewx", "Stvlx", "Stvlxl", "Stvrx", "Stvrxl",
        ],
        "vmxldst",
        true,
    ),
];

/// The constructors only the 750 has: the paired singles, whose primary
/// opcodes Xenon gives to VMX, the supervisor instructions of
/// `system.sail` (relift lifts no Xenon kernel code), and `mcrxr`, which the Cell PPE, Xenon's
/// core design, does not implement (Cell Broadband Engine Programming
/// Handbook 1.1, A.2.4.1).
const ONLY_750: &[&str] = &[
    "Mcrxr",
    "Mfmsr",
    "Mtmsr",
    "Rfi",
    "Mtsr",
    "Mfsr",
    "Mtsrin",
    "Mfsrin",
    "Dcbi",
    "Tlbie",
    "Tlbsync",
    "Dcbzl",
    "PsAddSub",
    "PsMul",
    "PsMulScalar",
    "PsDiv",
    "PsMulAdd",
    "PsMulAddScalar",
    "PsSum",
    "PsRes",
    "PsRsqrte",
    "PsMove",
    "PsMerge",
    "PsSel",
    "PsCmp",
    "PsqL",
    "PsqSt",
    "PsqLx",
    "PsqStx",
];

/// One encoding: a decode clause with its fixed bits.
struct Enc {
    name: &'static str,
    class: &'static str,
    /// The CPUs that have it: `any`, `xenon` or `750`.
    cpus: &'static str,
    mask: u32,
    value: u32,
    /// The fixed bits and values of the clauses of the other CPU, which the
    /// template never takes (opcode 4 is paired singles on the 750 and VMX
    /// on Xenon).
    foreign: Vec<(u64, u64)>,
}

impl Form for Enc {
    fn name(&self) -> String {
        self.name.to_string()
    }
    fn mask(&self) -> u64 {
        u64::from(self.mask)
    }
    fn value(&self) -> u64 {
        u64::from(self.value)
    }
    fn group(&self) -> Option<&'static str> {
        Some(GROUP)
    }
    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
    fn takes_clause(&self, mask: u64, value: u64) -> bool {
        !self.foreign.contains(&(mask, value))
    }
}

/// The text after the first parenthesis group of `rest` at depth 0 and the
/// group itself: a decode clause's pattern and its body.
fn split_pattern(rest: &str) -> Option<(&str, &str)> {
    let mut depth = 0i32;
    for (i, c) in rest.bytes().enumerate() {
        match c {
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return Some((&rest[..=i], &rest[i + 1..]));
                }
            }
            _ => {}
        }
    }
    None
}

/// The AST constructor a decode clause body builds: `X` in `Some(X(..))`.
fn constructor(body: &str) -> String {
    let inner = body.strip_prefix("Some(").unwrap_or(body);
    inner
        .split(|c: char| c == '(' || c.is_whitespace())
        .next()
        .unwrap_or_default()
        .to_string()
}

/// Copies the model's `decode` clauses into one group whose bodies run
/// `execute` through `ppc_run`, and gives each clause's constructor.
fn build_group(m: &mut Model) -> Vec<String> {
    let raws = m.funcs.get("decode").cloned().unwrap_or_default();
    let mut text = String::new();
    let mut ctors = Vec::new();
    for raw in &raws {
        let Some(rest) = raw.strip_prefix("function clause decode") else {
            continue;
        };
        let Some((pat, after)) = split_pattern(rest) else {
            continue;
        };
        let body = after.trim_start().strip_prefix('=').unwrap_or("").trim();
        ctors.push(constructor(body));
        let _ = write!(text, "function clause {GROUP} {pat} = ppc_run({body})\n\n");
    }
    m.load_text(&text);
    ctors
}

fn load(lib: &str, dir: &str) -> Result<(Model, Vec<Enc>), String> {
    cut::check_slots()?;
    let mut m = Model::load(Path::new(lib), Path::new(dir), FILES).map_err(|e| e.to_string())?;
    let ctors = build_group(&mut m);
    let mut seen: HashMap<String, usize> = HashMap::new();
    let mut encs: Vec<Enc> = Vec::new();
    for p in stage::clauses(&m, GROUP, 32) {
        let ctor = ctors.get(p.index).cloned().unwrap_or_default();
        let k = seen.entry(ctor.clone()).or_default();
        let &(_, names, class, ppc64) = FORMS
            .iter()
            .find(|(c, _, _, _)| *c == ctor)
            .ok_or_else(|| format!("decode clause of {ctor} is not in FORMS"))?;
        let name = *names
            .get(*k)
            .ok_or_else(|| format!("{ctor}: more decode clauses than names"))?;
        *k += 1;
        let cpus = if ppc64 {
            "xenon"
        } else if ONLY_750.contains(&ctor.as_str()) {
            "750"
        } else {
            "any"
        };
        let apart = |o: &Enc| o.cpus != "any" && cpus != "any" && o.cpus != cpus;
        if let Some(o) = encs
            .iter()
            .find(|o| (u64::from(o.value) ^ p.value) & u64::from(o.mask) & p.mask == 0 && !apart(o))
        {
            return Err(format!("{name} and {} share words", o.name));
        }
        encs.push(Enc {
            name,
            class,
            cpus,
            mask: p.mask as u32,
            value: p.value as u32,
            foreign: Vec::new(),
        });
    }
    let all: Vec<(u64, u64, &str)> = encs
        .iter()
        .map(|e| (u64::from(e.mask), u64::from(e.value), e.cpus))
        .collect();
    for e in &mut encs {
        e.foreign = all
            .iter()
            .filter(|(_, _, c)| e.cpus != "any" && *c != "any" && *c != e.cpus)
            .map(|(m, v, _)| (*m, *v))
            .collect();
    }
    for (ctor, names, _, _) in FORMS {
        if seen.get(*ctor).copied().unwrap_or(0) != names.len() {
            return Err(format!("{ctor}: the decode clauses and the names differ"));
        }
    }
    Ok((m, encs))
}

const HEADER: &str = "\
//! Generated by relift-cpu-ppc-gen from `cpus/ppc/sail/prelude.sail`,
//! `cpus/ppc/sail/ext.sail`, `fp.sail`, `paired.sail`, `vmx.sail`, `vmxfp.sail` and `vmx128.sail` (relift's own) and `cpus/ppc/sail/power.sail` (ported from the rems-project Sail POWER
//! model, BSD-2-Clause, see `NOTICE-sail-power` next to this crate's
//! manifest) with the Sail library at c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456.
//! Do not edit; see `cpus/ppc/gen/README.md` to regenerate.
";

fn write_table(encs: &[Enc]) -> String {
    let mut s = String::from(HEADER);
    s.push_str("\n/// A PowerPC encoding: a decode clause of the model.\n");
    s.push_str("#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]\npub enum Encoding {\n");
    for e in encs {
        let _ = writeln!(s, "    /// `{}`.", e.name.to_ascii_lowercase());
        let _ = writeln!(s, "    {},", e.name);
    }
    s.push_str("}\n\n/// Every encoding with its fixed bits, its template class and the CPUs\n/// that have it (`any`, `xenon` or `750`), in the model's decode order.\n");
    s.push_str("pub(crate) static FORMS: &[(Encoding, u32, u32, &str, &str)] = &[\n");
    for e in encs {
        let _ = writeln!(
            s,
            "    (Encoding::{}, {:#010x}, {:#010x}, \"{}\", \"{}\"),",
            e.name, e.mask, e.value, e.class, e.cpus
        );
    }
    s.push_str("];\n");
    s
}

fn write_lift(m: &Model, encs: &[Enc]) -> Result<String, String> {
    let mut s = String::from(HEADER);
    s.push_str("\n#![allow(non_snake_case, unused, clippy::all)]\n\n");
    s.push_str("use relift_ir::{BinOp, Builder, CmpOp, Order, UnOp, Width};\n\n");
    s.push_str("use super::rt::{self, St, Target};\nuse super::{GenFn, LiftError};\nuse crate::decode::Encoding;\nuse crate::regs;\n\n");
    let mut fails = Vec::new();
    let mut ok = Vec::new();
    for e in encs {
        match stage::template::<Ppc>(m, e) {
            Ok(t) => {
                s.push_str(&t.code);
                s.push('\n');
                ok.push(e.name);
            }
            Err(err) => fails.push(format!("{}: {err}", e.name)),
        }
    }
    if !fails.is_empty() {
        return Err(fails.join("\n"));
    }
    s.push_str("/// The generated template of `enc`.\npub(super) fn template(enc: Encoding) -> Option<GenFn> {\n    Some(match enc {\n");
    for n in &ok {
        let _ = writeln!(s, "        Encoding::{n} => {n},");
    }
    s.push_str("    })\n}\n");
    Ok(s)
}

fn real_main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 4 {
        eprintln!(
            "usage: relift-cpu-ppc-gen gen SAIL_LIB MODEL_DIR decode|lift | try SAIL_LIB MODEL_DIR NAME..."
        );
        return ExitCode::from(2);
    }
    let (m, encs) = match load(&args[1], &args[2]) {
        Ok(x) => x,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[0].as_str() {
        "try" => {
            for n in &args[3..] {
                match encs.iter().find(|e| e.name.eq_ignore_ascii_case(n)) {
                    None => println!("// {n}: no such encoding"),
                    Some(e) => match stage::template::<Ppc>(&m, e) {
                        Ok(t) => println!("{}", t.code),
                        Err(err) => println!("// {n}: {err}"),
                    },
                }
            }
            ExitCode::SUCCESS
        }
        "gen" => {
            let text = match args[3].as_str() {
                "decode" => Ok(write_table(&encs)),
                "lift" => write_lift(&m, &encs),
                _ => return ExitCode::from(2),
            };
            match text {
                Ok(t) => {
                    print!("{t}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::FAILURE
                }
            }
        }
        _ => ExitCode::from(2),
    }
}

fn main() -> ExitCode {
    std::thread::Builder::new()
        .stack_size(256 << 20)
        .spawn(real_main)
        .expect("spawns the worker thread")
        .join()
        .expect("worker finishes")
}
