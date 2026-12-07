/**
 * @file sysctl_table.c
 * @brief The sysctl values the macOS layer answers, by name and numeric MIB, every one read on a real Mac:
 * Apple M2 (Mac14,3), macOS 26.4.1 (25E253), captured 2026-12-05 over runtime/tools/macos/sysctl-names.txt.
 * The hw.optional rows keep only their names and MIBs: their values are the CPU profile's (cpu_profile.c).
 * Written by runtime/tools/macos/sysctl_table.py from a capture with runtime/tools/macos/sysctlcap.c; do not edit by hand.
 */
#if !defined(RL_MAC_X64)
#include "mac_priv.h"

static const uint8_t v0[] = { 0x00 };
static const uint8_t v1[] = { 0x44, 0x61, 0x72, 0x77, 0x69, 0x6e, 0x00 };
static const uint8_t v2[] = { 0x32, 0x35, 0x2e, 0x34, 0x2e, 0x30, 0x00 };
static const uint8_t v3[] = { 0x52, 0x0b, 0x03, 0x00 };
static const uint8_t v4[] = { 0x44, 0x61, 0x72, 0x77, 0x69, 0x6e, 0x20, 0x4b, 0x65, 0x72, 0x6e, 0x65, 0x6c, 0x20, 0x56, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x20, 0x32, 0x35, 0x2e, 0x34, 0x2e, 0x30, 0x3a, 0x20, 0x54, 0x68, 0x75, 0x20, 0x4d, 0x61, 0x72, 0x20, 0x31, 0x39, 0x20, 0x31, 0x39, 0x3a, 0x33, 0x33, 0x3a, 0x30, 0x39, 0x20, 0x50, 0x44, 0x54, 0x20, 0x32, 0x30, 0x32, 0x36, 0x3b, 0x20, 0x72, 0x6f, 0x6f, 0x74, 0x3a, 0x78, 0x6e, 0x75, 0x2d, 0x31, 0x32, 0x33, 0x37, 0x37, 0x2e, 0x31, 0x30, 0x31, 0x2e, 0x31, 0x35, 0x7e, 0x31, 0x2f, 0x52, 0x45, 0x4c, 0x45, 0x41, 0x53, 0x45, 0x5f, 0x41, 0x52, 0x4d, 0x36, 0x34, 0x5f, 0x54, 0x38, 0x31, 0x31, 0x32, 0x00 };
static const uint8_t v5[] = { 0x32, 0x35, 0x45, 0x32, 0x35, 0x33, 0x00 };
static const uint8_t v6[] = { 0x32, 0x36, 0x2e, 0x34, 0x2e, 0x31, 0x00 };
static const uint8_t v7[] = { 0x00 };
static const uint8_t v8[] = { 0x8a, 0x82, 0x88, 0xf3, 0x00, 0x00, 0x01, 0x70 };
static const uint8_t v9[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v10[] = { 0x00, 0x00, 0x10, 0x00 };
static const uint8_t v11[] = { 0x00, 0x28, 0x00, 0x00 };
static const uint8_t v12[] = { 0x00, 0x80, 0x1b, 0x6b, 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v13[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v14[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v15[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v16[] = { 0x61, 0x72, 0x6d, 0x36, 0x34, 0x00 };
static const uint8_t v17[] = { 0x4d, 0x61, 0x63, 0x31, 0x34, 0x2c, 0x33, 0x00 };
static const uint8_t v18[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v19[] = { 0xd2, 0x04, 0x00, 0x00 };
static const uint8_t v20[] = { 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v21[] = { 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v22[] = { 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00 };
static const uint8_t v23[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v24[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v25[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v26[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v27[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v28[] = { 0x0c, 0x00, 0x00, 0x01 };
static const uint8_t v29[] = { 0x02, 0x00, 0x00, 0x00 };
static const uint8_t v30[] = { 0x3d, 0xd8, 0x33, 0xda };
static const uint8_t v31[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v32[] = { 0 };
static const uint8_t v33[] = { 0 };
static const uint8_t v34[] = { 0 };
static const uint8_t v35[] = { 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v36[] = { 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v37[] = { 0x02, 0x00, 0x00, 0x00 };
static const uint8_t v38[] = { 0x00, 0x40, 0x00, 0x00 };
static const uint8_t v39[] = { 0 };
static const uint8_t v40[] = { 0 };
static const uint8_t v41[] = { 0 };
static const uint8_t v42[] = { 0 };
static const uint8_t v43[] = { 0 };
static const uint8_t v44[] = { 0 };
static const uint8_t v45[] = { 0 };
static const uint8_t v46[] = { 0 };
static const uint8_t v47[] = { 0 };
static const uint8_t v48[] = { 0 };
static const uint8_t v49[] = { 0 };
static const uint8_t v50[] = { 0 };
static const uint8_t v51[] = { 0 };
static const uint8_t v52[] = { 0 };
static const uint8_t v53[] = { 0 };
static const uint8_t v54[] = { 0 };
static const uint8_t v55[] = { 0 };
static const uint8_t v56[] = { 0 };
static const uint8_t v57[] = { 0 };
static const uint8_t v58[] = { 0 };
static const uint8_t v59[] = { 0 };
static const uint8_t v60[] = { 0 };
static const uint8_t v61[] = { 0 };
static const uint8_t v62[] = { 0 };
static const uint8_t v63[] = { 0 };
static const uint8_t v64[] = { 0 };
static const uint8_t v65[] = { 0 };
static const uint8_t v66[] = { 0 };
static const uint8_t v67[] = { 0 };
static const uint8_t v68[] = { 0 };
static const uint8_t v69[] = { 0 };
static const uint8_t v70[] = { 0 };
static const uint8_t v71[] = { 0 };
static const uint8_t v72[] = { 0 };
static const uint8_t v73[] = { 0 };
static const uint8_t v74[] = { 0 };
static const uint8_t v75[] = { 0 };
static const uint8_t v76[] = { 0 };
static const uint8_t v77[] = { 0 };
static const uint8_t v78[] = { 0 };
static const uint8_t v79[] = { 0 };
static const uint8_t v80[] = { 0 };
static const uint8_t v81[] = { 0 };
static const uint8_t v82[] = { 0 };
static const uint8_t v83[] = { 0 };
static const uint8_t v84[] = { 0 };
static const uint8_t v85[] = { 0 };
static const uint8_t v86[] = { 0 };
static const uint8_t v87[] = { 0 };
static const uint8_t v88[] = { 0 };
static const uint8_t v89[] = { 0 };
static const uint8_t v90[] = { 0 };
static const uint8_t v91[] = { 0 };
static const uint8_t v92[] = { 0 };
static const uint8_t v93[] = { 0 };
static const uint8_t v94[] = { 0 };
static const uint8_t v95[] = { 0 };
static const uint8_t v96[] = { 0 };
static const uint8_t v97[] = { 0 };
static const uint8_t v98[] = { 0 };
static const uint8_t v99[] = { 0 };
static const uint8_t v100[] = { 0 };
static const uint8_t v101[] = { 0 };
static const uint8_t v102[] = { 0 };
static const uint8_t v103[] = { 0 };
static const uint8_t v104[] = { 0 };
static const uint8_t v105[] = { 0 };
static const uint8_t v106[] = { 0 };
static const uint8_t v107[] = { 0 };
static const uint8_t v108[] = { 0 };
static const uint8_t v109[] = { 0 };
static const uint8_t v110[] = { 0 };
static const uint8_t v111[] = { 0 };
static const uint8_t v112[] = { 0 };
static const uint8_t v113[] = { 0 };
static const uint8_t v114[] = { 0 };
static const uint8_t v115[] = { 0 };
static const uint8_t v116[] = { 0 };
static const uint8_t v117[] = { 0 };
static const uint8_t v118[] = { 0 };
static const uint8_t v119[] = { 0 };
static const uint8_t v120[] = { 0 };
static const uint8_t v121[] = { 0 };
static const uint8_t v122[] = { 0x47, 0xa8, 0x11, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x07, 0x26, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v123[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v124[] = { 0x32, 0x36, 0x2e, 0x34, 0x00 };

const mac_sysctl mac_sysctls[] = {
    { "kern.bootargs", { 1, 147 }, 2u, 3u, v0, 1u },
    { "kern.ostype", { 1, 1 }, 2u, 3u, v1, 7u },
    { "kern.osrelease", { 1, 2 }, 2u, 3u, v2, 7u },
    { "kern.osrevision", { 1, 3 }, 2u, 2u, v3, 4u },
    { "kern.version", { 1, 4 }, 2u, 3u, v4, 104u },
    { "kern.osversion", { 1, 65 }, 2u, 3u, v5, 7u },
    { "kern.osproductversion", { 1, 142 }, 2u, 3u, v6, 7u },
    { "kern.osproductversioncompat", { 1, 141 }, 2u, 3u, v7, 1u },
    { "kern.osvariant_status", { 1, 145 }, 2u, 4u, v8, 8u },
    { "kern.safeboot", { 1, 66 }, 2u, 2u, v9, 4u },
    { "kern.argmax", { 1, 8 }, 2u, 2u, v10, 4u },
    { "kern.maxfilesperproc", { 1, 29 }, 2u, 2u, v11, 4u },
    { "kern.usrstack64", { 1, 59 }, 2u, 4u, v12, 8u },
    { "kern.secure_kernel", { 1, 295 }, 2u, 2u, v13, 4u },
    { "kern.hv_vmm_present", { 1, 294 }, 2u, 2u, v14, 4u },
    { "sysctl.proc_translated", { 0, 100 }, 2u, 2u, v15, 4u },
    { "hw.machine", { 6, 1 }, 2u, 3u, v16, 6u },
    { "hw.model", { 6, 2 }, 2u, 3u, v17, 8u },
    { "hw.ncpu", { 6, 3 }, 2u, 2u, v18, 4u },
    { "hw.byteorder", { 6, 4 }, 2u, 2u, v19, 4u },
    { "hw.pagesize", { 6, 115 }, 2u, 4u, v20, 8u },
    { "hw.cachelinesize", { 6, 123 }, 2u, 4u, v21, 8u },
    { "hw.memsize", { 6, 24 }, 2u, 4u, v22, 8u },
    { "hw.activecpu", { 6, 25 }, 2u, 2u, v23, 4u },
    { "hw.logicalcpu", { 6, 106 }, 2u, 2u, v24, 4u },
    { "hw.logicalcpu_max", { 6, 107 }, 2u, 2u, v25, 4u },
    { "hw.physicalcpu", { 6, 104 }, 2u, 2u, v26, 4u },
    { "hw.physicalcpu_max", { 6, 105 }, 2u, 2u, v27, 4u },
    { "hw.cputype", { 6, 108 }, 2u, 2u, v28, 4u },
    { "hw.cpusubtype", { 6, 109 }, 2u, 2u, v29, 4u },
    { "hw.cpufamily", { 6, 111 }, 2u, 2u, v30, 4u },
    { "hw.cpu64bit_capable", { 6, 110 }, 2u, 2u, v31, 4u },
    { "hw.optional.arm64", { 6, 102, 144 }, 3u, 2u, v32, 0u },
    { "hw.optional.arm.FEAT_PAuth", { 6, 102, 100, 122 }, 4u, 2u, v33, 0u },
    { "hw.optional.arm.caps", { 6, 102, 100, 169 }, 4u, 4u, v34, 0u },
    { "hw.l1dcachesize", { 6, 125 }, 2u, 4u, v35, 8u },
    { "hw.l2cachesize", { 6, 126 }, 2u, 4u, v36, 8u },
    { "hw.nperflevels", { 6, 137 }, 2u, 2u, v37, 4u },
    { "vm.pagesize", { 2, 254 }, 2u, 2u, v38, 4u },
    { "hw.optional.arm.FEAT_CRC32", { 6, 102, 100, 100 }, 4u, 2u, v39, 0u },
    { "hw.optional.arm.FEAT_FlagM", { 6, 102, 100, 101 }, 4u, 2u, v40, 0u },
    { "hw.optional.arm.FEAT_FlagM2", { 6, 102, 100, 102 }, 4u, 2u, v41, 0u },
    { "hw.optional.arm.FEAT_FHM", { 6, 102, 100, 103 }, 4u, 2u, v42, 0u },
    { "hw.optional.arm.FEAT_DotProd", { 6, 102, 100, 104 }, 4u, 2u, v43, 0u },
    { "hw.optional.arm.FEAT_SHA3", { 6, 102, 100, 105 }, 4u, 2u, v44, 0u },
    { "hw.optional.arm.FEAT_RDM", { 6, 102, 100, 106 }, 4u, 2u, v45, 0u },
    { "hw.optional.arm.FEAT_LSE", { 6, 102, 100, 107 }, 4u, 2u, v46, 0u },
    { "hw.optional.arm.FEAT_SHA256", { 6, 102, 100, 108 }, 4u, 2u, v47, 0u },
    { "hw.optional.arm.FEAT_SHA512", { 6, 102, 100, 109 }, 4u, 2u, v48, 0u },
    { "hw.optional.arm.FEAT_SHA1", { 6, 102, 100, 110 }, 4u, 2u, v49, 0u },
    { "hw.optional.arm.FEAT_AES", { 6, 102, 100, 111 }, 4u, 2u, v50, 0u },
    { "hw.optional.arm.FEAT_PMULL", { 6, 102, 100, 112 }, 4u, 2u, v51, 0u },
    { "hw.optional.arm.FEAT_SPECRES", { 6, 102, 100, 113 }, 4u, 2u, v52, 0u },
    { "hw.optional.arm.FEAT_SPECRES2", { 6, 102, 100, 114 }, 4u, 2u, v53, 0u },
    { "hw.optional.arm.FEAT_SB", { 6, 102, 100, 115 }, 4u, 2u, v54, 0u },
    { "hw.optional.arm.FEAT_FRINTTS", { 6, 102, 100, 116 }, 4u, 2u, v55, 0u },
    { "hw.optional.arm.FEAT_PACIMP", { 6, 102, 100, 117 }, 4u, 2u, v56, 0u },
    { "hw.optional.arm.FEAT_LRCPC", { 6, 102, 100, 118 }, 4u, 2u, v57, 0u },
    { "hw.optional.arm.FEAT_LRCPC2", { 6, 102, 100, 119 }, 4u, 2u, v58, 0u },
    { "hw.optional.arm.FEAT_FCMA", { 6, 102, 100, 120 }, 4u, 2u, v59, 0u },
    { "hw.optional.arm.FEAT_JSCVT", { 6, 102, 100, 121 }, 4u, 2u, v60, 0u },
    { "hw.optional.arm.FEAT_PAuth2", { 6, 102, 100, 123 }, 4u, 2u, v61, 0u },
    { "hw.optional.arm.FEAT_FPAC", { 6, 102, 100, 124 }, 4u, 2u, v62, 0u },
    { "hw.optional.arm.FEAT_FPACCOMBINE", { 6, 102, 100, 125 }, 4u, 2u, v63, 0u },
    { "hw.optional.arm.FEAT_DPB", { 6, 102, 100, 126 }, 4u, 2u, v64, 0u },
    { "hw.optional.arm.FEAT_DPB2", { 6, 102, 100, 127 }, 4u, 2u, v65, 0u },
    { "hw.optional.arm.FEAT_BF16", { 6, 102, 100, 128 }, 4u, 2u, v66, 0u },
    { "hw.optional.arm.FEAT_EBF16", { 6, 102, 100, 129 }, 4u, 2u, v67, 0u },
    { "hw.optional.arm.FEAT_I8MM", { 6, 102, 100, 130 }, 4u, 2u, v68, 0u },
    { "hw.optional.arm.FEAT_WFxT", { 6, 102, 100, 131 }, 4u, 2u, v69, 0u },
    { "hw.optional.arm.FEAT_RPRES", { 6, 102, 100, 132 }, 4u, 2u, v70, 0u },
    { "hw.optional.arm.FEAT_CSSC", { 6, 102, 100, 133 }, 4u, 2u, v71, 0u },
    { "hw.optional.arm.FEAT_HBC", { 6, 102, 100, 134 }, 4u, 2u, v72, 0u },
    { "hw.optional.arm.FEAT_ECV", { 6, 102, 100, 135 }, 4u, 2u, v73, 0u },
    { "hw.optional.arm.FEAT_AFP", { 6, 102, 100, 136 }, 4u, 2u, v74, 0u },
    { "hw.optional.arm.FEAT_LSE2", { 6, 102, 100, 137 }, 4u, 2u, v75, 0u },
    { "hw.optional.arm.FEAT_CSV2", { 6, 102, 100, 138 }, 4u, 2u, v76, 0u },
    { "hw.optional.arm.FEAT_CSV3", { 6, 102, 100, 139 }, 4u, 2u, v77, 0u },
    { "hw.optional.arm.FEAT_DIT", { 6, 102, 100, 140 }, 4u, 2u, v78, 0u },
    { "hw.optional.arm.AdvSIMD", { 6, 102, 100, 141 }, 4u, 2u, v79, 0u },
    { "hw.optional.arm.AdvSIMD_HPFPCvt", { 6, 102, 100, 142 }, 4u, 2u, v80, 0u },
    { "hw.optional.arm.FEAT_FP16", { 6, 102, 100, 143 }, 4u, 2u, v81, 0u },
    { "hw.optional.arm.FEAT_SSBS", { 6, 102, 100, 144 }, 4u, 2u, v82, 0u },
    { "hw.optional.arm.FEAT_BTI", { 6, 102, 100, 145 }, 4u, 2u, v83, 0u },
    { "hw.optional.arm.FEAT_SME", { 6, 102, 100, 146 }, 4u, 2u, v84, 0u },
    { "hw.optional.arm.FEAT_SME2", { 6, 102, 100, 147 }, 4u, 2u, v85, 0u },
    { "hw.optional.arm.FEAT_SME2p1", { 6, 102, 100, 148 }, 4u, 2u, v86, 0u },
    { "hw.optional.arm.FEAT_MTE", { 6, 102, 100, 149 }, 4u, 2u, v87, 0u },
    { "hw.optional.arm.FEAT_MTE2", { 6, 102, 100, 150 }, 4u, 2u, v88, 0u },
    { "hw.optional.arm.FEAT_MTE3", { 6, 102, 100, 151 }, 4u, 2u, v89, 0u },
    { "hw.optional.arm.FEAT_MTE4", { 6, 102, 100, 152 }, 4u, 2u, v90, 0u },
    { "hw.optional.arm.FEAT_MTE_ASYNC", { 6, 102, 100, 153 }, 4u, 2u, v91, 0u },
    { "hw.optional.arm.FEAT_MTE_STORE_ONLY", { 6, 102, 100, 154 }, 4u, 2u, v92, 0u },
    { "hw.optional.arm.SME_F32F32", { 6, 102, 100, 155 }, 4u, 2u, v93, 0u },
    { "hw.optional.arm.SME_BI32I32", { 6, 102, 100, 156 }, 4u, 2u, v94, 0u },
    { "hw.optional.arm.SME_B16F32", { 6, 102, 100, 157 }, 4u, 2u, v95, 0u },
    { "hw.optional.arm.SME_F16F32", { 6, 102, 100, 158 }, 4u, 2u, v96, 0u },
    { "hw.optional.arm.SME_I8I32", { 6, 102, 100, 159 }, 4u, 2u, v97, 0u },
    { "hw.optional.arm.SME_I16I32", { 6, 102, 100, 160 }, 4u, 2u, v98, 0u },
    { "hw.optional.arm.FEAT_SME_F64F64", { 6, 102, 100, 161 }, 4u, 2u, v99, 0u },
    { "hw.optional.arm.FEAT_SME_I16I64", { 6, 102, 100, 162 }, 4u, 2u, v100, 0u },
    { "hw.optional.arm.FEAT_SME_F16F16", { 6, 102, 100, 163 }, 4u, 2u, v101, 0u },
    { "hw.optional.arm.FEAT_SME_B16B16", { 6, 102, 100, 164 }, 4u, 2u, v102, 0u },
    { "hw.optional.arm.FEAT_SVE_B16B16", { 6, 102, 100, 165 }, 4u, 2u, v103, 0u },
    { "hw.optional.arm.FP_SyncExceptions", { 6, 102, 100, 166 }, 4u, 2u, v104, 0u },
    { "hw.optional.arm.FEAT_MTE_CANONICAL_TAGS", { 6, 102, 100, 167 }, 4u, 2u, v105, 0u },
    { "hw.optional.arm.FEAT_MTE_NO_ADDRESS_TAGS", { 6, 102, 100, 168 }, 4u, 2u, v106, 0u },
    { "hw.optional.arm.sme_max_svl_b", { 6, 102, 100, 170 }, 4u, 2u, v107, 0u },
    { "hw.optional.floatingpoint", { 6, 102, 101 }, 3u, 2u, v108, 0u },
    { "hw.optional.neon", { 6, 102, 131 }, 3u, 2u, v109, 0u },
    { "hw.optional.neon_hpfp", { 6, 102, 132 }, 3u, 2u, v110, 0u },
    { "hw.optional.neon_fp16", { 6, 102, 133 }, 3u, 2u, v111, 0u },
    { "hw.optional.armv8_crc32", { 6, 102, 134 }, 3u, 2u, v112, 0u },
    { "hw.optional.armv8_gpi", { 6, 102, 135 }, 3u, 2u, v113, 0u },
    { "hw.optional.armv8_1_atomics", { 6, 102, 136 }, 3u, 2u, v114, 0u },
    { "hw.optional.armv8_2_fhm", { 6, 102, 137 }, 3u, 2u, v115, 0u },
    { "hw.optional.armv8_2_sha512", { 6, 102, 138 }, 3u, 2u, v116, 0u },
    { "hw.optional.armv8_2_sha3", { 6, 102, 139 }, 3u, 2u, v117, 0u },
    { "hw.optional.armv8_3_compnum", { 6, 102, 140 }, 3u, 2u, v118, 0u },
    { "hw.optional.watchpoint", { 6, 102, 141 }, 3u, 2u, v119, 0u },
    { "hw.optional.breakpoint", { 6, 102, 142 }, 3u, 2u, v120, 0u },
    { "hw.optional.ucnormal_mem", { 6, 102, 143 }, 3u, 2u, v121, 0u },
    { "kern.boottime", { 1, 21 }, 2u, 5u, v122, 16u },
    { "security.mac.lockdown_mode_state", { 103, 101, 108 }, 3u, 2u, v123, 4u },
    { "kern.iossupportversion", { 1, 144 }, 2u, 3u, v124, 5u },
};

const uint32_t mac_sysctl_count = 125u;
#endif

