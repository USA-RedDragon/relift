/**
 * @file os.h
 * @brief The Atari 8-bit operating system as high level emulation: the
 * fixed entry points programs call (the vector table at $E450, CIO, SIO,
 * SETVBV, the handler tables), the NMI, RESET and IRQ vectors, cold and
 * warm start, the vertical blank and interrupt dispatch, and the E:, S:,
 * K:, P:, C: and D: handlers, all in C (Atari OS User's Manual and the OS
 * listing's interface facts, De Re Atari, Mapping the Atari, the Altirra
 * Hardware Reference Manual; facts only).
 *
 * The OS ROM range holds an image relift builds (rl_a8_os_image) with no
 * byte of Atari's firmware: each entry of the vector table is a JMP to
 * itself, the handler tables hold the addresses of HLE routines, and the
 * hardware vectors at $FFFA-$FFFF point at the HLE NMI, RESET and IRQ
 * entries. The machine maps it as any OS ROM (PORTB banking included), so a
 * program that reads a vector or a handler table finds a usable address.
 * The character set at $E000 (and the international set at $CC00 on the
 * XL/XE) is the caller's (NULL leaves it blank).
 *
 * Dispatch: the CPU runtime looks for lifted code first; an OS address with
 * none comes here (rl_a8_cpu_set_hle), and every HLE address is one
 * function that switches on c->pc. A routine ends as the instruction that
 * ends its ROM counterpart: RTS pops the return address and returns RL_OK
 * (the return of a lifted JSR's host call), RTI pops P and the address, and
 * a JMP through a RAM vector (VVBLKI, VVBLKD, VDSLST, CARTRUN, DOSVEC) is a
 * tail call through dispatch. A call the OS makes into the program
 * (CARTINIT, DOSINI, the boot continuation, a timer routine, a handler a
 * program put in HATABS) pushes a return address as JSR does and calls the
 * lifted code in a host frame; its RTS returns there. Cycles are charged as
 * plausible costs of the ROM routines; long waits (SIO transfers, a key
 * read) charge in slices and run the machine through rl_sync, so interrupts
 * are taken while the OS waits.
 */
#ifndef RELIFT_A8_OS_H
#define RELIFT_A8_OS_H

#include "cpu.h"

/** @brief The vector table: fixed entry points of every OS revision ($E480-$E48F on the XL/XE only). */
enum rl_a8_os_vector {
    RL_A8_DISKIV = 0xE450, RL_A8_DSKINV = 0xE453, RL_A8_CIOV = 0xE456, RL_A8_SIOV = 0xE459, RL_A8_SETVBV = 0xE45C,
    RL_A8_SYSVBV = 0xE45F, RL_A8_XITVBV = 0xE462, RL_A8_SIOINV = 0xE465, RL_A8_SENDEV = 0xE468, RL_A8_INTINV = 0xE46B,
    RL_A8_CIOINV = 0xE46E, RL_A8_BLKBDV = 0xE471, RL_A8_WARMSV = 0xE474, RL_A8_COLDSV = 0xE477, RL_A8_RBLOKV = 0xE47A,
    RL_A8_CSOPIV = 0xE47D, RL_A8_PUPDIV = 0xE480, RL_A8_SLFTSV = 0xE483, RL_A8_PENTV = 0xE486, RL_A8_PHUNLV = 0xE489,
    RL_A8_PHINIV = 0xE48C, RL_A8_GPDVV = 0xE48F
};

/** @brief The device handler tables (open-1, close-1, get-1, put-1, status-1, special-1, JMP init). */
enum rl_a8_os_table {
    RL_A8_EDITRV = 0xE400, RL_A8_SCRENV = 0xE410, RL_A8_KEYBDV = 0xE420, RL_A8_PRINTV = 0xE430, RL_A8_CASETV = 0xE440,
    /** @brief The HLE D: handler's table (no ROM counterpart: on the machine DOS brings D:). */
    RL_A8_DISKV = 0xE4C0,
    /** @brief The name "E:" the OS opens IOCB 0 with. */
    RL_A8_HLE_EDNAME = 0xE4F0
};

/** @brief Entry points of the floating point package. */
enum rl_a8_os_fp {
    RL_A8_AFP = 0xD800, RL_A8_FASC = 0xD8E6, RL_A8_IFP = 0xD9AA, RL_A8_FPI = 0xD9D2, RL_A8_ZFR0 = 0xDA44,
    RL_A8_ZF1 = 0xDA46, RL_A8_ZFL = 0xDA48, RL_A8_INTLBF = 0xDA51, RL_A8_FSUB = 0xDA60, RL_A8_FADD = 0xDA66,
    RL_A8_FMUL = 0xDADB, RL_A8_FDIV = 0xDB28, RL_A8_SKPSPC = 0xDBA1, RL_A8_ISDIGT = 0xDBAF, RL_A8_NORMALIZE = 0xDC00,
    RL_A8_PLYEVL = 0xDD40, RL_A8_FLD0R = 0xDD89, RL_A8_FLD0P = 0xDD8D, RL_A8_FLD1R = 0xDD98, RL_A8_FLD1P = 0xDD9C,
    RL_A8_FST0R = 0xDDA7, RL_A8_FST0P = 0xDDAB, RL_A8_FMOVE = 0xDDB6, RL_A8_EXP = 0xDDC0, RL_A8_EXP10 = 0xDDCC,
    RL_A8_LOG = 0xDECD, RL_A8_LOG10 = 0xDED1
};

/** @brief HLE routines with no fixed address: the hardware vectors and RAM vectors point here. */
enum rl_a8_os_entry {
    RL_A8_HLE_NMI = 0xE500, RL_A8_HLE_IRQ = 0xE501, RL_A8_HLE_RESET = 0xE502, RL_A8_HLE_PLARTI = 0xE503,
    RL_A8_HLE_RTI = 0xE504, RL_A8_HLE_KEYBD = 0xE505, RL_A8_HLE_BREAK = 0xE506, RL_A8_HLE_IRQDISP = 0xE507,
    RL_A8_HLE_RTS = 0xE508, RL_A8_HLE_MEMOPAD = 0xE509, RL_A8_HLE_RETURN = 0xE50A, RL_A8_HLE_NOTOPEN = 0xE50B,
    /** @brief Handler routines: base + 8 * handler + function (0 open, 1 close, 2 get, 3 put, 4 status, 5 special, 6 init). */
    RL_A8_HLE_HANDLERS = 0xE510
};

/** @brief The handlers of the OS in the order of RL_A8_HLE_HANDLERS. */
enum rl_a8_os_handler { RL_A8_DEV_E, RL_A8_DEV_S, RL_A8_DEV_K, RL_A8_DEV_P, RL_A8_DEV_C, RL_A8_DEV_D, RL_A8_DEV_COUNT };

/** @brief Size of an OS image: 16 KB at $C000 for the XL/XE, 10 KB at $D800 for the 400/800. */
#define RL_A8_OS_XL_SIZE 0x4000u
#define RL_A8_OS_800_SIZE 0x2800u

/** @brief A file the HLE D: handler holds open on an IOCB (DOS 2 layout). */
typedef struct rl_a8_os_file {
    uint8_t mode;
    uint8_t unit;
    uint8_t fileno;
    uint8_t slot;
    uint16_t first;
    uint16_t sector;
    uint16_t sectors;
    uint16_t pos;
    uint16_t len;
    bool dirty;
    bool eof;
    /** @brief Directory listing: the next entry, the pattern and the line being returned. */
    uint8_t dir_next;
    bool dir_done;
    bool dir_free;
    char pattern[11];
    uint8_t line[24];
    uint8_t line_len, line_pos;
    uint8_t buf[256];
} rl_a8_os_file;

/** @brief Counters for tests and the run report. */
typedef struct rl_a8_os_stats {
    uint64_t calls, cio, sio, vbis, dlis, irqs, keys, guest_calls, cold, warm;
} rl_a8_os_stats;

/** @brief The HLE OS of one machine. */
typedef struct rl_a8_os {
    rl_a8_cpu *h;
    rl_a8_model model;
    bool xl;
    /** @brief The image the machine maps as its OS ROM (cfg.os, cfg.os_size). */
    uint8_t image[RL_A8_OS_XL_SIZE];
    size_t image_size;
    /** @brief Install the HLE D: handler at cold start (a booted DOS adds its own entry after it). */
    bool dos;
    /** @brief The machine cycle after which an OS wait for a key ends the run (RL_PEND_EXIT_PROCESS, code 0); 0 never. */
    uint64_t deadline;
    /** @brief The run reached the memo pad (no cartridge or boot program took over), and a key wait passed the deadline. */
    bool idle;
    bool waited_out;
    /** @brief E: the logical line GET returns, its length and the next byte. */
    uint8_t line[128];
    uint8_t line_len, line_pos;
    bool line_ready;
    rl_a8_os_file file[8];
    rl_a8_os_stats st;
} rl_a8_os;

/** @brief Writes the OS image for model (RL_A8_OS_XL_SIZE or RL_A8_OS_800_SIZE bytes) into out; font is 1 KB or NULL. Returns the size. */
size_t rl_a8_os_image(rl_a8_model model, const uint8_t *font, uint8_t *out);
/** @brief Clears os and builds its image for model; pass os->image and os->image_size as the machine's OS ROM. */
void rl_a8_os_init(rl_a8_os *os, rl_a8_model model, const uint8_t *font);
/** @brief Sends h's dispatch misses in the OS range to os. */
void rl_a8_os_attach(rl_a8_os *os, rl_a8_cpu *h);
/** @brief Powers the computer up through the RESET vector: cold start, cartridge, boot, run. Returns as rl_a8_cpu_run. */
int rl_a8_os_boot(rl_a8_os *os);
/** @brief The HLE function for pc when the OS image shows there and pc is an HLE address, else NULL. */
rl_fn rl_a8_os_find(void *os, uint64_t pc);

#endif
