/**
 * @file cpucheck.c
 * @brief The start check of a host build's CPU (relift/cpucheck.h): CPUID and XGETBV on x86-64, getauxval on
 * Linux and Android arm64, sysctl on Apple arm64. A game build compiles this file without the build's CPU flag and
 * with RL_CPU_CHECK, which runs the check from a constructor before the program's other constructors.
 */
#include <relift/cpucheck.h>
#include <relift/finish.h>
#include <relift/host_x86.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__)
#define RL_CPU_X86 1
#elif defined(__aarch64__) && defined(__APPLE__)
#include <sys/sysctl.h>
#define RL_CPU_APPLE_ARM 1
#elif defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#define RL_CPU_LINUX_ARM 1
#endif

#ifdef RL_HOST_VIDEO
extern bool SDL_ShowSimpleMessageBox(uint32_t flags, const char *title, const char *message, void *window);
#endif

static int hidden(const char *feature)
{
    const char *h = getenv("RELIFT_CPU_HIDE");
    size_t n = strlen(feature);
    while (h && *h) {
        const char *end = strchr(h, ',');
        size_t len = end ? (size_t)(end - h) : strlen(h);
        if (len == n && !strncmp(h, feature, n))
            return 1;
        h = end ? end + 1 : NULL;
    }
    return 0;
}

#if defined(RL_CPU_X86) || defined(RL_CPU_LINUX_ARM) || defined(RL_CPU_APPLE_ARM)
static int same_feature(const volatile char *a, const volatile char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}
#endif

#ifdef RL_CPU_X86
enum { EAX, EBX, ECX, EDX };
enum { STATE_NONE, STATE_YMM, STATE_ZMM };

/** @brief One x86 extension: its CPUID leaf, subleaf, register and bit, and the register state the OS must save. */
typedef struct x86_feature {
    const char *name;
    uint32_t leaf, sub;
    uint8_t reg, bit, state;
} x86_feature;

static const x86_feature x86_features[] = {
    {"sse3", 1, 0, ECX, 0, STATE_NONE},
    {"pclmul", 1, 0, ECX, 1, STATE_NONE},
    {"ssse3", 1, 0, ECX, 9, STATE_NONE},
    {"fma", 1, 0, ECX, 12, STATE_YMM},
    {"cx16", 1, 0, ECX, 13, STATE_NONE},
    {"sse4.1", 1, 0, ECX, 19, STATE_NONE},
    {"sse4.2", 1, 0, ECX, 20, STATE_NONE},
    {"movbe", 1, 0, ECX, 22, STATE_NONE},
    {"popcnt", 1, 0, ECX, 23, STATE_NONE},
    {"aes", 1, 0, ECX, 25, STATE_NONE},
    {"avx", 1, 0, ECX, 28, STATE_YMM},
    {"f16c", 1, 0, ECX, 29, STATE_YMM},
    {"bmi", 7, 0, EBX, 3, STATE_NONE},
    {"avx2", 7, 0, EBX, 5, STATE_YMM},
    {"bmi2", 7, 0, EBX, 8, STATE_NONE},
    {"avx512f", 7, 0, EBX, 16, STATE_ZMM},
    {"avx512dq", 7, 0, EBX, 17, STATE_ZMM},
    {"adx", 7, 0, EBX, 19, STATE_NONE},
    {"avx512ifma", 7, 0, EBX, 21, STATE_ZMM},
    {"avx512cd", 7, 0, EBX, 28, STATE_ZMM},
    {"sha", 7, 0, EBX, 29, STATE_NONE},
    {"avx512bw", 7, 0, EBX, 30, STATE_ZMM},
    {"avx512vl", 7, 0, EBX, 31, STATE_ZMM},
    {"avx512vbmi", 7, 0, ECX, 1, STATE_ZMM},
    {"avx512vbmi2", 7, 0, ECX, 6, STATE_ZMM},
    {"gfni", 7, 0, ECX, 8, STATE_NONE},
    {"vaes", 7, 0, ECX, 9, STATE_YMM},
    {"vpclmulqdq", 7, 0, ECX, 10, STATE_YMM},
    {"avx512vnni", 7, 0, ECX, 11, STATE_ZMM},
    {"avx512bitalg", 7, 0, ECX, 12, STATE_ZMM},
    {"avx512vpopcntdq", 7, 0, ECX, 14, STATE_ZMM},
    {"avx512fp16", 7, 0, EDX, 23, STATE_ZMM},
    {"avxvnni", 7, 1, EAX, 4, STATE_YMM},
    {"avx512bf16", 7, 1, EAX, 5, STATE_ZMM},
    {"sahf", 0x80000001u, 0, ECX, 0, STATE_NONE},
    {"lzcnt", 0x80000001u, 0, ECX, 5, STATE_NONE},
    {"sse4a", 0x80000001u, 0, ECX, 6, STATE_NONE},
    {"prfchw", 0x80000001u, 0, ECX, 8, STATE_NONE},
};

static int has_feature(const char *feature)
{
    for (size_t i = 0; i < sizeof x86_features / sizeof x86_features[0]; i++) {
        const x86_feature *f = &x86_features[i];
        if (!same_feature(f->name, feature))
            continue;
        uint32_t r[4];
        if (!rl_x86_cpuid(f->leaf, f->sub, r) || !(r[f->reg] & (1u << f->bit)))
            return 0;
        uint64_t want = f->state == STATE_ZMM ? 0xe6 : f->state == STATE_YMM ? 0x6 : 0;
        return (rl_x86_xcr0() & want) == want;
    }
    return -1;
}
#elif defined(RL_CPU_APPLE_ARM)
static const char *const apple_features[][2] = {
    {"lse", "hw.optional.arm.FEAT_LSE"},         {"rcpc", "hw.optional.arm.FEAT_LRCPC"},
    {"dotprod", "hw.optional.arm.FEAT_DotProd"}, {"fp16", "hw.optional.arm.FEAT_FP16"},
    {"crc32", "hw.optional.armv8_crc32"},        {"aes", "hw.optional.arm.FEAT_AES"},
    {"sha2", "hw.optional.arm.FEAT_SHA256"},     {"sha3", "hw.optional.arm.FEAT_SHA3"},
    {"jscvt", "hw.optional.arm.FEAT_JSCVT"},     {"frint", "hw.optional.arm.FEAT_FRINTTS"},
    {"fcma", "hw.optional.arm.FEAT_FCMA"},       {"bf16", "hw.optional.arm.FEAT_BF16"},
    {"i8mm", "hw.optional.arm.FEAT_I8MM"},       {"rdm", "hw.optional.arm.FEAT_RDM"},
    {"fhm", "hw.optional.arm.FEAT_FHM"},         {"sve", ""},
    {"sve2", ""},
};

static int has_feature(const char *feature)
{
    for (size_t i = 0; i < sizeof apple_features / sizeof apple_features[0]; i++) {
        if (!same_feature(apple_features[i][0], feature))
            continue;
        if (!apple_features[i][1][0])
            return 0;
        int v = 0;
        size_t len = sizeof v;
        if (sysctlbyname(apple_features[i][1], &v, &len, NULL, 0) != 0)
            return 0;
        return v != 0;
    }
    return -1;
}
#elif defined(RL_CPU_LINUX_ARM)
/** @brief One arm64 extension: its AT_HWCAP (word 1) or AT_HWCAP2 (word 2) bit. */
typedef struct arm_feature {
    const char *name;
    uint8_t word, bit;
} arm_feature;

static const unsigned long *early_auxv;

static unsigned long arm_caps(unsigned long tag)
{
    if (!early_auxv)
        return getauxval(tag);
    for (const unsigned long *p = early_auxv; p[0]; p += 2)
        if (p[0] == tag)
            return p[1];
    return 0;
}

static const arm_feature arm_features[] = {
    {"aes", 1, 3},    {"sha2", 1, 6},  {"crc32", 1, 7},    {"lse", 1, 8},   {"fp16", 1, 10},
    {"jscvt", 1, 13}, {"fcma", 1, 14}, {"rcpc", 1, 15},    {"sha3", 1, 17}, {"dotprod", 1, 20},
    {"sve", 1, 22},   {"sve2", 2, 1},  {"frint", 2, 8},    {"i8mm", 2, 13}, {"bf16", 2, 14},
    {"rdm", 1, 12},   {"fhm", 1, 23},
};

static int has_feature(const char *feature)
{
    for (size_t i = 0; i < sizeof arm_features / sizeof arm_features[0]; i++) {
        if (!same_feature(arm_features[i].name, feature))
            continue;
        unsigned long caps = arm_caps(arm_features[i].word == 1 ? AT_HWCAP : AT_HWCAP2);
        return (caps >> arm_features[i].bit) & 1;
    }
    return -1;
}
#else
static int has_feature(const char *feature)
{
    (void)feature;
    return -1;
}
#endif

int rl_cpu_has(const char *feature)
{
    int v = has_feature(feature);
    if (v >= 0 && hidden(feature))
        return 0;
    return v;
}

size_t rl_cpu_missing(const rl_cpu_build *b, const char **out, size_t cap)
{
    size_t n = 0;
    for (size_t i = 0; b && b->features && i < b->count; i++) {
        if (rl_cpu_has(b->features[i]) == 0) {
            if (n < cap)
                out[n] = b->features[i];
            n++;
        }
    }
    return n;
}

#if defined(RL_CPU_X86) || defined(RL_CPU_APPLE_ARM)
static void trim(char *s)
{
    size_t a = 0, n = strlen(s);
    while (s[a] == ' ')
        a++;
    while (n > a && s[n - 1] == ' ')
        n--;
    memmove(s, s + a, n - a);
    s[n - a] = 0;
}
#endif

const char *rl_cpu_model(char *buf, size_t cap)
{
    if (!cap)
        return "";
    buf[0] = 0;
#if defined(RL_CPU_X86)
    uint32_t r[12];
    if (cap > 48 && rl_x86_cpuid(0x80000002u, 0, r) && rl_x86_cpuid(0x80000003u, 0, r + 4) &&
        rl_x86_cpuid(0x80000004u, 0, r + 8)) {
        memcpy(buf, r, 48);
        buf[48] = 0;
        trim(buf);
    }
#elif defined(RL_CPU_APPLE_ARM)
    size_t len = cap;
    if (sysctlbyname("machdep.cpu.brand_string", buf, &len, NULL, 0) != 0)
        buf[0] = 0;
    buf[cap - 1] = 0;
    trim(buf);
#endif
    if (!buf[0]) {
#if defined(__aarch64__)
        snprintf(buf, cap, "an arm64 CPU");
#else
        snprintf(buf, cap, "an x86-64 CPU");
#endif
    }
    return buf;
}

int rl_cpu_message(const rl_cpu_build *b, const char *const *missing, size_t n, const char *model, char *out,
                   size_t cap)
{
    char list[1024] = "";
    size_t at = 0;
    for (size_t i = 0; i < n && at < sizeof list; i++) {
        int w = snprintf(list + at, sizeof list - at, "%s%s", i ? ", " : "", missing[i]);
        if (w < 0)
            break;
        at += (size_t)w;
    }
#if defined(__aarch64__)
    const char *any = "any-arm64, which runs on any 64-bit Arm computer";
#else
    const char *any = "any-pc, which runs on any 64-bit PC";
#endif
    return snprintf(out, cap,
                    "This build of the game was made for: %s (CPU type %s).\n"
                    "This computer's CPU, %s, lacks %s, which the build's code uses.\n"
                    "\n"
                    "To play on this computer, build the game again with relift:\n"
                    "- on this computer: relift build, which builds for the computer it runs on; or\n"
                    "- on the other computer: relift build --cpu NAME, with a NAME this computer's CPU is, "
                    "such as --cpu %s (relift build --help lists the names).\n",
                    b->name ? b->name : "?", b->cpu ? b->cpu : "?", model, list, any);
}

void rl_cpu_check(const rl_cpu_build *b)
{
    const char *missing[64];
    size_t n = rl_cpu_missing(b, missing, 64);
    if (!n)
        return;
    if (n > 64)
        n = 64;
    char model[128], msg[4096];
    rl_cpu_message(b, missing, n, rl_cpu_model(model, sizeof model), msg, sizeof msg);
    fputs(msg, stderr);
    fflush(stderr);
#ifdef RL_HOST_VIDEO
    const char *video = getenv("RELIFT_VIDEO");
    if (!video || strcmp(video, "headless"))
        SDL_ShowSimpleMessageBox(0x10u, "This game needs another CPU", msg, NULL);
#endif
    rl_finish_exit(1);
}

#ifdef RL_CPU_CHECK
#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__) && (defined(RL_CPU_X86) || defined(RL_CPU_LINUX_ARM))
#include <sys/syscall.h>
#else
#include <unistd.h>
#endif

static void append(volatile char **at, const volatile char *end, const char *s)
{
    while (s && *s && *at < end)
        *(*at)++ = *s++;
}

static _Noreturn void reject_cpu(const char *msg, size_t len)
{
#if defined(_WIN32)
    DWORD written;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), msg, (DWORD)len, &written, NULL);
    ExitProcess(1);
#elif defined(__linux__) && defined(RL_CPU_X86)
    long result;
    __asm__ volatile("syscall"
                     : "=a"(result)
                     : "a"(SYS_write), "D"(2), "S"(msg), "d"(len)
                     : "rcx", "r11", "memory");
    __asm__ volatile("syscall" : : "a"(SYS_exit_group), "D"(1) : "rcx", "r11", "memory");
    __builtin_unreachable();
#elif defined(RL_CPU_LINUX_ARM)
    register long nr __asm__("x8") = SYS_write;
    register long fd __asm__("x0") = 2;
    register const char *data __asm__("x1") = msg;
    register size_t size __asm__("x2") = len;
    __asm__ volatile("svc 0" : "+r"(fd) : "r"(nr), "r"(data), "r"(size) : "memory");
    nr = SYS_exit_group;
    fd = 1;
    __asm__ volatile("svc 0" : : "r"(nr), "r"(fd) : "memory");
    __builtin_unreachable();
#else
    (void)write(2, msg, len);
    _exit(1);
#endif
}

static void check_hardware(void)
{
    const rl_cpu_build *b = &rl_cpu_build_info;
    char msg[2048];
    volatile char *at = msg;
    const char *end = msg + sizeof msg;
    for (size_t i = 0; i < b->count; i++) {
        if (has_feature(b->features[i]) != 0)
            continue;
        if (at == msg) {
            append(&at, end, "This build of the game was made for: ");
            append(&at, end, b->name);
            append(&at, end, " (CPU type ");
            append(&at, end, b->cpu);
            append(&at, end, ").\nThis computer's CPU lacks ");
        } else {
            append(&at, end, ", ");
        }
        append(&at, end, b->features[i]);
    }
    if (at != msg) {
        append(&at, end,
               ".\nRebuild on this computer with relift build, or use relift build "
               "--cpu NAME.\n");
        reject_cpu(msg, (size_t)(at - msg));
    }
}

#if defined(__GLIBC__)
static void cpu_preinit(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
#ifdef RL_CPU_LINUX_ARM
    while (*envp)
        envp++;
    early_auxv = (const unsigned long *)(envp + 1);
#endif
    check_hardware();
#ifdef RL_CPU_LINUX_ARM
    early_auxv = NULL;
#endif
}

typedef void (*preinit_fn)(int, char **, char **);
__attribute__((used, section(".preinit_array"))) static const preinit_fn early_check = cpu_preinit;
#elif defined(_WIN32)
static void NTAPI cpu_tls(void *module, DWORD reason, void *reserved)
{
    (void)module;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        check_hardware();
}

__attribute__((used, section(".CRT$XLB"))) static const PIMAGE_TLS_CALLBACK early_check = cpu_tls;
#elif defined(__APPLE__)
__attribute__((constructor(0))) static void cpu_preinit(void) { check_hardware(); }
#endif

#ifdef _WIN32
/** @brief Runs the check before the program's other constructors; `--relift-info` skips it. */
__attribute__((constructor(101))) static void cpu_check_at_start(void)
{
    const char *line = GetCommandLineA();
    if (line && strstr(line, " --relift-info"))
        return;
    rl_cpu_check(&rl_cpu_build_info);
}
#else
/**
 * @brief Runs the check before the program's other constructors. ELF and Mach-O loaders pass the arguments to
 * constructors; `--relift-info` skips the check, so a launcher reads the document on any computer.
 */
__attribute__((constructor(101))) static void cpu_check_at_start(int argc, char **argv)
{
#if !defined(__GLIBC__) && !defined(__APPLE__)
    check_hardware();
#endif
    for (int i = 1; argv && i < argc; i++)
        if (argv[i] && !strcmp(argv[i], "--relift-info"))
            return;
    rl_cpu_check(&rl_cpu_build_info);
}
#endif
#endif
