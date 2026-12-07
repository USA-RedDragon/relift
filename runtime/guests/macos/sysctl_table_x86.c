/**
 * @file sysctl_table_x86.c
 * @brief The sysctl values the macOS layer answers, by name and numeric MIB, every one read on a real Mac:
 * Apple M2 (Mac14,3), macOS 26.4.1 (25E253), an x86_64 process under Rosetta, captured 2026-12-06 over runtime/tools/macos/sysctl-names.txt.
 * An x86_64 process's answers (RL_MAC_X64), the hw.optional rows with the Mac's values.
 * Written by runtime/tools/macos/sysctl_table.py from a capture with runtime/tools/macos/sysctlcap.c; do not edit by hand.
 */
#if defined(RL_MAC_X64)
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
static const uint8_t v12[] = { 0x00, 0x80, 0xf2, 0x05, 0x03, 0x00, 0x00, 0x00 };
static const uint8_t v13[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v14[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v15[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v16[] = { 0x78, 0x38, 0x36, 0x5f, 0x36, 0x34, 0x00 };
static const uint8_t v17[] = { 0x4d, 0x61, 0x63, 0x31, 0x34, 0x2c, 0x33, 0x00 };
static const uint8_t v18[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v19[] = { 0xd2, 0x04, 0x00, 0x00 };
static const uint8_t v20[] = { 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v21[] = { 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v22[] = { 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00 };
static const uint8_t v23[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v24[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v25[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v26[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v27[] = { 0x08, 0x00, 0x00, 0x00 };
static const uint8_t v28[] = { 0x07, 0x00, 0x00, 0x00 };
static const uint8_t v29[] = { 0x04, 0x00, 0x00, 0x00 };
static const uint8_t v30[] = { 0xec, 0x5e, 0x3b, 0x57 };
static const uint8_t v31[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v32[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v33[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v34[] = { 0xff, 0xef, 0xff, 0xd3, 0x7f, 0x00, 0x0e, 0x0c, 0x00, 0x02, 0x00, 0x00 };
static const uint8_t v35[] = { 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v36[] = { 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v37[] = { 0x02, 0x00, 0x00, 0x00 };
static const uint8_t v38[] = { 0x00, 0x40, 0x00, 0x00 };
static const uint8_t v39[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v40[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v41[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v42[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v43[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v44[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v45[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v46[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v47[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v48[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v49[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v50[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v51[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v52[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v53[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v54[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v55[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v56[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v57[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v58[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v59[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v60[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v61[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v62[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v63[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v64[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v65[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v66[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v67[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v68[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v69[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v70[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v71[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v72[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v73[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v74[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v75[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v76[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v77[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v78[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v79[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v80[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v81[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v82[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v83[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v84[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v85[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v86[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v87[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v88[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v89[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v90[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v91[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v92[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v93[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v94[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v95[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v96[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v97[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v98[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v99[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v100[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v101[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v102[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v103[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v104[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v105[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v106[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v107[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v108[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v109[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v110[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v111[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v112[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v113[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v114[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v115[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v116[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v117[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v118[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v119[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v120[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v121[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v122[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v123[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v124[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v125[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v126[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v127[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v128[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v129[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v130[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v131[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v132[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v133[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v134[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v135[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v136[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v137[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v138[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v139[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v140[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v141[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v142[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v143[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v144[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v145[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v146[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v147[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v148[] = { 0x04, 0x00, 0x00, 0x00 };
static const uint8_t v149[] = { 0x06, 0x00, 0x00, 0x00 };
static const uint8_t v150[] = { 0x01, 0x00, 0x00, 0x00 };
static const uint8_t v151[] = { 0x47, 0xa8, 0x11, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x94, 0xf7, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v152[] = { 0x00, 0x00, 0x00, 0x00 };
static const uint8_t v153[] = { 0x32, 0x36, 0x2e, 0x34, 0x00 };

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
    { "hw.machine", { 6, 1 }, 2u, 3u, v16, 7u },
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
    { "hw.optional.arm64", { 6, 102, 144 }, 3u, 2u, v32, 4u },
    { "hw.optional.arm.FEAT_PAuth", { 6, 102, 100, 122 }, 4u, 2u, v33, 4u },
    { "hw.optional.arm.caps", { 6, 102, 100, 169 }, 4u, 4u, v34, 12u },
    { "hw.l1dcachesize", { 6, 125 }, 2u, 4u, v35, 8u },
    { "hw.l2cachesize", { 6, 126 }, 2u, 4u, v36, 8u },
    { "hw.nperflevels", { 6, 137 }, 2u, 2u, v37, 4u },
    { "vm.pagesize", { 2, 254 }, 2u, 2u, v38, 4u },
    { "hw.optional.arm.FEAT_CRC32", { 6, 102, 100, 100 }, 4u, 2u, v39, 4u },
    { "hw.optional.arm.FEAT_FlagM", { 6, 102, 100, 101 }, 4u, 2u, v40, 4u },
    { "hw.optional.arm.FEAT_FlagM2", { 6, 102, 100, 102 }, 4u, 2u, v41, 4u },
    { "hw.optional.arm.FEAT_FHM", { 6, 102, 100, 103 }, 4u, 2u, v42, 4u },
    { "hw.optional.arm.FEAT_DotProd", { 6, 102, 100, 104 }, 4u, 2u, v43, 4u },
    { "hw.optional.arm.FEAT_SHA3", { 6, 102, 100, 105 }, 4u, 2u, v44, 4u },
    { "hw.optional.arm.FEAT_RDM", { 6, 102, 100, 106 }, 4u, 2u, v45, 4u },
    { "hw.optional.arm.FEAT_LSE", { 6, 102, 100, 107 }, 4u, 2u, v46, 4u },
    { "hw.optional.arm.FEAT_SHA256", { 6, 102, 100, 108 }, 4u, 2u, v47, 4u },
    { "hw.optional.arm.FEAT_SHA512", { 6, 102, 100, 109 }, 4u, 2u, v48, 4u },
    { "hw.optional.arm.FEAT_SHA1", { 6, 102, 100, 110 }, 4u, 2u, v49, 4u },
    { "hw.optional.arm.FEAT_AES", { 6, 102, 100, 111 }, 4u, 2u, v50, 4u },
    { "hw.optional.arm.FEAT_PMULL", { 6, 102, 100, 112 }, 4u, 2u, v51, 4u },
    { "hw.optional.arm.FEAT_SPECRES", { 6, 102, 100, 113 }, 4u, 2u, v52, 4u },
    { "hw.optional.arm.FEAT_SPECRES2", { 6, 102, 100, 114 }, 4u, 2u, v53, 4u },
    { "hw.optional.arm.FEAT_SB", { 6, 102, 100, 115 }, 4u, 2u, v54, 4u },
    { "hw.optional.arm.FEAT_FRINTTS", { 6, 102, 100, 116 }, 4u, 2u, v55, 4u },
    { "hw.optional.arm.FEAT_PACIMP", { 6, 102, 100, 117 }, 4u, 2u, v56, 4u },
    { "hw.optional.arm.FEAT_LRCPC", { 6, 102, 100, 118 }, 4u, 2u, v57, 4u },
    { "hw.optional.arm.FEAT_LRCPC2", { 6, 102, 100, 119 }, 4u, 2u, v58, 4u },
    { "hw.optional.arm.FEAT_FCMA", { 6, 102, 100, 120 }, 4u, 2u, v59, 4u },
    { "hw.optional.arm.FEAT_JSCVT", { 6, 102, 100, 121 }, 4u, 2u, v60, 4u },
    { "hw.optional.arm.FEAT_PAuth2", { 6, 102, 100, 123 }, 4u, 2u, v61, 4u },
    { "hw.optional.arm.FEAT_FPAC", { 6, 102, 100, 124 }, 4u, 2u, v62, 4u },
    { "hw.optional.arm.FEAT_FPACCOMBINE", { 6, 102, 100, 125 }, 4u, 2u, v63, 4u },
    { "hw.optional.arm.FEAT_DPB", { 6, 102, 100, 126 }, 4u, 2u, v64, 4u },
    { "hw.optional.arm.FEAT_DPB2", { 6, 102, 100, 127 }, 4u, 2u, v65, 4u },
    { "hw.optional.arm.FEAT_BF16", { 6, 102, 100, 128 }, 4u, 2u, v66, 4u },
    { "hw.optional.arm.FEAT_EBF16", { 6, 102, 100, 129 }, 4u, 2u, v67, 4u },
    { "hw.optional.arm.FEAT_I8MM", { 6, 102, 100, 130 }, 4u, 2u, v68, 4u },
    { "hw.optional.arm.FEAT_WFxT", { 6, 102, 100, 131 }, 4u, 2u, v69, 4u },
    { "hw.optional.arm.FEAT_RPRES", { 6, 102, 100, 132 }, 4u, 2u, v70, 4u },
    { "hw.optional.arm.FEAT_CSSC", { 6, 102, 100, 133 }, 4u, 2u, v71, 4u },
    { "hw.optional.arm.FEAT_HBC", { 6, 102, 100, 134 }, 4u, 2u, v72, 4u },
    { "hw.optional.arm.FEAT_ECV", { 6, 102, 100, 135 }, 4u, 2u, v73, 4u },
    { "hw.optional.arm.FEAT_AFP", { 6, 102, 100, 136 }, 4u, 2u, v74, 4u },
    { "hw.optional.arm.FEAT_LSE2", { 6, 102, 100, 137 }, 4u, 2u, v75, 4u },
    { "hw.optional.arm.FEAT_CSV2", { 6, 102, 100, 138 }, 4u, 2u, v76, 4u },
    { "hw.optional.arm.FEAT_CSV3", { 6, 102, 100, 139 }, 4u, 2u, v77, 4u },
    { "hw.optional.arm.FEAT_DIT", { 6, 102, 100, 140 }, 4u, 2u, v78, 4u },
    { "hw.optional.arm.AdvSIMD", { 6, 102, 100, 141 }, 4u, 2u, v79, 4u },
    { "hw.optional.arm.AdvSIMD_HPFPCvt", { 6, 102, 100, 142 }, 4u, 2u, v80, 4u },
    { "hw.optional.arm.FEAT_FP16", { 6, 102, 100, 143 }, 4u, 2u, v81, 4u },
    { "hw.optional.arm.FEAT_SSBS", { 6, 102, 100, 144 }, 4u, 2u, v82, 4u },
    { "hw.optional.arm.FEAT_BTI", { 6, 102, 100, 145 }, 4u, 2u, v83, 4u },
    { "hw.optional.arm.FEAT_SME", { 6, 102, 100, 146 }, 4u, 2u, v84, 4u },
    { "hw.optional.arm.FEAT_SME2", { 6, 102, 100, 147 }, 4u, 2u, v85, 4u },
    { "hw.optional.arm.FEAT_SME2p1", { 6, 102, 100, 148 }, 4u, 2u, v86, 4u },
    { "hw.optional.arm.FEAT_MTE", { 6, 102, 100, 149 }, 4u, 2u, v87, 4u },
    { "hw.optional.arm.FEAT_MTE2", { 6, 102, 100, 150 }, 4u, 2u, v88, 4u },
    { "hw.optional.arm.FEAT_MTE3", { 6, 102, 100, 151 }, 4u, 2u, v89, 4u },
    { "hw.optional.arm.FEAT_MTE4", { 6, 102, 100, 152 }, 4u, 2u, v90, 4u },
    { "hw.optional.arm.FEAT_MTE_ASYNC", { 6, 102, 100, 153 }, 4u, 2u, v91, 4u },
    { "hw.optional.arm.FEAT_MTE_STORE_ONLY", { 6, 102, 100, 154 }, 4u, 2u, v92, 4u },
    { "hw.optional.arm.SME_F32F32", { 6, 102, 100, 155 }, 4u, 2u, v93, 4u },
    { "hw.optional.arm.SME_BI32I32", { 6, 102, 100, 156 }, 4u, 2u, v94, 4u },
    { "hw.optional.arm.SME_B16F32", { 6, 102, 100, 157 }, 4u, 2u, v95, 4u },
    { "hw.optional.arm.SME_F16F32", { 6, 102, 100, 158 }, 4u, 2u, v96, 4u },
    { "hw.optional.arm.SME_I8I32", { 6, 102, 100, 159 }, 4u, 2u, v97, 4u },
    { "hw.optional.arm.SME_I16I32", { 6, 102, 100, 160 }, 4u, 2u, v98, 4u },
    { "hw.optional.arm.FEAT_SME_F64F64", { 6, 102, 100, 161 }, 4u, 2u, v99, 4u },
    { "hw.optional.arm.FEAT_SME_I16I64", { 6, 102, 100, 162 }, 4u, 2u, v100, 4u },
    { "hw.optional.arm.FEAT_SME_F16F16", { 6, 102, 100, 163 }, 4u, 2u, v101, 4u },
    { "hw.optional.arm.FEAT_SME_B16B16", { 6, 102, 100, 164 }, 4u, 2u, v102, 4u },
    { "hw.optional.arm.FEAT_SVE_B16B16", { 6, 102, 100, 165 }, 4u, 2u, v103, 4u },
    { "hw.optional.arm.FP_SyncExceptions", { 6, 102, 100, 166 }, 4u, 2u, v104, 4u },
    { "hw.optional.arm.FEAT_MTE_CANONICAL_TAGS", { 6, 102, 100, 167 }, 4u, 2u, v105, 4u },
    { "hw.optional.arm.FEAT_MTE_NO_ADDRESS_TAGS", { 6, 102, 100, 168 }, 4u, 2u, v106, 4u },
    { "hw.optional.arm.sme_max_svl_b", { 6, 102, 100, 170 }, 4u, 2u, v107, 4u },
    { "hw.optional.floatingpoint", { 6, 102, 101 }, 3u, 2u, v108, 4u },
    { "hw.optional.mmx", { 6, 102, 102 }, 3u, 2u, v109, 4u },
    { "hw.optional.sse", { 6, 102, 103 }, 3u, 2u, v110, 4u },
    { "hw.optional.sse2", { 6, 102, 104 }, 3u, 2u, v111, 4u },
    { "hw.optional.sse3", { 6, 102, 105 }, 3u, 2u, v112, 4u },
    { "hw.optional.supplementalsse3", { 6, 102, 106 }, 3u, 2u, v113, 4u },
    { "hw.optional.sse4_1", { 6, 102, 107 }, 3u, 2u, v114, 4u },
    { "hw.optional.sse4_2", { 6, 102, 108 }, 3u, 2u, v115, 4u },
    { "hw.optional.x86_64", { 6, 102, 109 }, 3u, 2u, v116, 4u },
    { "hw.optional.aes", { 6, 102, 110 }, 3u, 2u, v117, 4u },
    { "hw.optional.avx1_0", { 6, 102, 111 }, 3u, 2u, v118, 4u },
    { "hw.optional.rdrand", { 6, 102, 112 }, 3u, 2u, v119, 4u },
    { "hw.optional.f16c", { 6, 102, 113 }, 3u, 2u, v120, 4u },
    { "hw.optional.enfstrg", { 6, 102, 114 }, 3u, 2u, v121, 4u },
    { "hw.optional.fma", { 6, 102, 115 }, 3u, 2u, v122, 4u },
    { "hw.optional.avx2_0", { 6, 102, 116 }, 3u, 2u, v123, 4u },
    { "hw.optional.bmi1", { 6, 102, 117 }, 3u, 2u, v124, 4u },
    { "hw.optional.bmi2", { 6, 102, 118 }, 3u, 2u, v125, 4u },
    { "hw.optional.rtm", { 6, 102, 119 }, 3u, 2u, v126, 4u },
    { "hw.optional.hle", { 6, 102, 120 }, 3u, 2u, v127, 4u },
    { "hw.optional.adx", { 6, 102, 121 }, 3u, 2u, v128, 4u },
    { "hw.optional.mpx", { 6, 102, 122 }, 3u, 2u, v129, 4u },
    { "hw.optional.sgx", { 6, 102, 123 }, 3u, 2u, v130, 4u },
    { "hw.optional.avx512f", { 6, 102, 124 }, 3u, 2u, v131, 4u },
    { "hw.optional.avx512cd", { 6, 102, 125 }, 3u, 2u, v132, 4u },
    { "hw.optional.avx512dq", { 6, 102, 126 }, 3u, 2u, v133, 4u },
    { "hw.optional.avx512bw", { 6, 102, 127 }, 3u, 2u, v134, 4u },
    { "hw.optional.avx512vl", { 6, 102, 128 }, 3u, 2u, v135, 4u },
    { "hw.optional.avx512ifma", { 6, 102, 129 }, 3u, 2u, v136, 4u },
    { "hw.optional.avx512vbmi", { 6, 102, 130 }, 3u, 2u, v137, 4u },
    { "hw.optional.neon", { 6, 102, 131 }, 3u, 2u, v138, 4u },
    { "hw.optional.neon_hpfp", { 6, 102, 132 }, 3u, 2u, v139, 4u },
    { "hw.optional.neon_fp16", { 6, 102, 133 }, 3u, 2u, v140, 4u },
    { "hw.optional.armv8_crc32", { 6, 102, 134 }, 3u, 2u, v141, 4u },
    { "hw.optional.armv8_gpi", { 6, 102, 135 }, 3u, 2u, v142, 4u },
    { "hw.optional.armv8_1_atomics", { 6, 102, 136 }, 3u, 2u, v143, 4u },
    { "hw.optional.armv8_2_fhm", { 6, 102, 137 }, 3u, 2u, v144, 4u },
    { "hw.optional.armv8_2_sha512", { 6, 102, 138 }, 3u, 2u, v145, 4u },
    { "hw.optional.armv8_2_sha3", { 6, 102, 139 }, 3u, 2u, v146, 4u },
    { "hw.optional.armv8_3_compnum", { 6, 102, 140 }, 3u, 2u, v147, 4u },
    { "hw.optional.watchpoint", { 6, 102, 141 }, 3u, 2u, v148, 4u },
    { "hw.optional.breakpoint", { 6, 102, 142 }, 3u, 2u, v149, 4u },
    { "hw.optional.ucnormal_mem", { 6, 102, 143 }, 3u, 2u, v150, 4u },
    { "kern.boottime", { 1, 21 }, 2u, 5u, v151, 16u },
    { "security.mac.lockdown_mode_state", { 103, 101, 108 }, 3u, 2u, v152, 4u },
    { "kern.iossupportversion", { 1, 144 }, 2u, 3u, v153, 5u },
};

const uint32_t mac_sysctl_count = 154u;
#endif

