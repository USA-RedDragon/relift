/**
 * @file os_int.h
 * @brief Shared parts of the HLE OS (os.c, cio.c, dos.c): the OS variable
 * addresses of the database (Atari OS User's Manual, Mapping the Atari;
 * interface facts), the access helpers and how a routine ends.
 */
#ifndef RELIFT_A8_OS_INT_H
#define RELIFT_A8_OS_INT_H

#include "os.h"

#include <string.h>

/** @brief Page zero. */
enum {
    Z_CASINI = 0x02, Z_RAMLO = 0x04, Z_TRAMSZ = 0x06, Z_TSTDAT = 0x07, Z_WARMST = 0x08, Z_BOOTQ = 0x09,
    Z_DOSVEC = 0x0A, Z_DOSINI = 0x0C, Z_APPMHI = 0x0E, Z_POKMSK = 0x10, Z_BRKKEY = 0x11, Z_RTCLOK = 0x12,
    Z_BUFADR = 0x15, Z_ICHIDZ = 0x20, Z_ICDNOZ = 0x21, Z_ICCOMZ = 0x22, Z_ICSTAZ = 0x23, Z_ICBALZ = 0x24,
    Z_ICPTLZ = 0x26, Z_ICBLLZ = 0x28, Z_ICAX1Z = 0x2A, Z_ICAX2Z = 0x2B, Z_ICIDNO = 0x2E, Z_CIOCHR = 0x2F,
    Z_STATUS = 0x30, Z_CRITIC = 0x42, Z_CKEY = 0x4A, Z_CASSBT = 0x4B, Z_DSTAT = 0x4C, Z_ATRACT = 0x4D,
    Z_DRKMSK = 0x4E, Z_COLRSH = 0x4F, Z_LMARGN = 0x52, Z_RMARGN = 0x53, Z_ROWCRS = 0x54, Z_COLCRS = 0x55,
    Z_DINDEX = 0x57, Z_SAVMSC = 0x58, Z_OLDROW = 0x5A, Z_OLDCOL = 0x5B, Z_OLDCHR = 0x5D, Z_OLDADR = 0x5E,
    Z_PALNTS = 0x62, Z_RAMTOP = 0x6A, Z_KEYDEF = 0x79, Z_SWPFLG = 0x7B
};

/** @brief Pages 2 and 3. */
enum {
    V_VDSLST = 0x0200, V_VPRCED = 0x0202, V_VINTER = 0x0204, V_VBREAK = 0x0206, V_VKEYBD = 0x0208,
    V_VSERIN = 0x020A, V_VSEROR = 0x020C, V_VSEROC = 0x020E, V_VTIMR1 = 0x0210, V_VTIMR2 = 0x0212,
    V_VTIMR4 = 0x0214, V_VIMIRQ = 0x0216, V_CDTMV1 = 0x0218, V_VVBLKI = 0x0222, V_VVBLKD = 0x0224,
    V_CDTMA1 = 0x0226, V_CDTMA2 = 0x0228, V_CDTMF3 = 0x022A, V_SRTIMR = 0x022B, V_CDTMF4 = 0x022C,
    V_CDTMF5 = 0x022E, V_SDMCTL = 0x022F, V_SDLSTL = 0x0230, V_SSKCTL = 0x0232, V_LPENH = 0x0234,
    V_LPENV = 0x0235, V_BRKKY = 0x0236, V_COLDST = 0x0244, V_DFLAGS = 0x0240, V_DBSECT = 0x0241,
    V_BOOTAD = 0x0242, V_DSKTIM = 0x0246, V_GPRIOR = 0x026F, V_PADDL0 = 0x0270, V_STICK0 = 0x0278,
    V_PTRIG0 = 0x027C, V_STRIG0 = 0x0284, V_TXTROW = 0x0290, V_TXTCOL = 0x0291, V_TINDEX = 0x0293,
    V_TXTMSC = 0x0294, V_TABMAP = 0x02A3, V_LOGMAP = 0x02B2, V_INVFLG = 0x02B6, V_SHFLOK = 0x02BE,
    V_BOTSCR = 0x02BF, V_PCOLR0 = 0x02C0, V_COLOR0 = 0x02C4, V_DSCTLN = 0x02D5, V_KRPDEL = 0x02D9,
    V_KEYREP = 0x02DA, V_NOCLIK = 0x02DB, V_HELPFG = 0x02DC, V_RAMSIZ = 0x02E4, V_MEMTOP = 0x02E5,
    V_MEMLO = 0x02E7, V_DVSTAT = 0x02EA, V_CRSINH = 0x02F0, V_KEYDEL = 0x02F1, V_CH1 = 0x02F2,
    V_CHACT = 0x02F3, V_CHBAS = 0x02F4, V_ATACHR = 0x02FB, V_CH = 0x02FC, V_FILDAT = 0x02FD, V_DSPFLG = 0x02FE,
    V_SSFLAG = 0x02FF, V_DDEVIC = 0x0300, V_DUNIT = 0x0301, V_DCOMND = 0x0302, V_DSTATS = 0x0303,
    V_DBUFLO = 0x0304, V_DTIMLO = 0x0306, V_DBYTLO = 0x0308, V_DAUX1 = 0x030A, V_DAUX2 = 0x030B,
    V_HATABS = 0x031A, V_IOCB = 0x0340, V_PUPBT1 = 0x033D, V_CASBUF = 0x03FD, V_BASICF = 0x03F8
};

/** @brief Hardware registers the OS touches. */
enum {
    H_TRIG0 = 0xD010, H_COLPM0 = 0xD012, H_COLPF0 = 0xD016, H_COLPF1 = 0xD017, H_COLBK = 0xD01A, H_PAL = 0xD014,
    H_PRIOR = 0xD01B, H_CONSOL = 0xD01F, H_POT0 = 0xD200, H_AUDCTL = 0xD208, H_KBCODE = 0xD209, H_POTGO = 0xD20B,
    H_IRQEN = 0xD20E, H_SKCTL = 0xD20F, H_SKSTAT = 0xD20F, H_PORTA = 0xD300, H_PORTB = 0xD301, H_PACTL = 0xD302,
    H_PBCTL = 0xD303, H_DMACTL = 0xD400, H_CHACTL = 0xD401, H_DLISTL = 0xD402, H_DLISTH = 0xD403,
    H_CHBASE = 0xD409, H_PENH = 0xD40C, H_PENV = 0xD40D, H_NMIEN = 0xD40E, H_NMIST = 0xD40F
};

/** @brief CIO commands and status codes. */
enum {
    CIO_OPEN = 3, CIO_GETREC = 5, CIO_GETCHR = 7, CIO_PUTREC = 9, CIO_PUTCHR = 11, CIO_CLOSE = 12, CIO_STATUS = 13,
    CIO_DRAWTO = 17, CIO_FILL = 18
};
enum {
    ST_OK = 1, ST_BREAK = 0x80, ST_INUSE = 0x81, ST_NODEV = 0x82, ST_WRONLY = 0x83, ST_BADCMD = 0x84,
    ST_NOTOPEN = 0x85, ST_BADIOCB = 0x86, ST_RDONLY = 0x87, ST_EOF = 0x88, ST_TRUNC = 0x89, ST_TIMEOUT = 0x8A,
    ST_NAK = 0x8B, ST_DEVERR = 0x90, ST_CURSOR = 0x8D, ST_NOTIMPL = 0x92, ST_SCRMEM = 0x93, ST_DRIVE = 0xA0,
    ST_FILES = 0xA1, ST_FULL = 0xA2, ST_FILENUM = 0xA4, ST_NAME = 0xA5, ST_POINT = 0xA6, ST_LOCKED = 0xA7,
    ST_NOTFOUND = 0xAA
};

/** @brief How a routine ends (os_entry carries it out); a routine may also return RL_PENDING. */
enum { OS_RTS = 0x100, OS_RTI, OS_JMP, OS_PLARTI };

/** @brief The routine running: the OS, its CPU runtime and the context. */
typedef struct os_run {
    rl_a8_os *os;
    rl_ctx *c;
    uint8_t *mem;
    /** @brief Where a wait syncs (the routine's address) and where OS_JMP goes. */
    uint16_t pc;
    uint16_t jump;
} os_run;

static inline uint8_t rd(const os_run *r, uint16_t a) { return r->mem[a]; }
static inline uint16_t rdw(const os_run *r, uint16_t a) { return (uint16_t)(r->mem[a] | r->mem[(uint16_t)(a + 1u)] << 8); }

/** @brief A store to RAM; a store that may hit ROM or a device goes through the bus. */
static inline void wr(os_run *r, uint16_t a, uint8_t v)
{
    uint8_t src = r->os->h->m->page[a >> RL_A8_PAGE_SHIFT].src;
    if (src == RL_A8_SRC_RAM || src == RL_A8_SRC_XRAM)
        r->mem[a] = v;
    else if (a >= 0x8000u || (a >= 0x5000u && a < 0x5800u))
        rl_io_write(r->c, r->mem, a, 1, v);
}

static inline void wrw(os_run *r, uint16_t a, uint16_t v)
{
    wr(r, a, (uint8_t)v);
    wr(r, (uint16_t)(a + 1u), (uint8_t)(v >> 8));
}

static inline void charge(os_run *r, int64_t n) { r->c->time.budget -= n; }

static inline uint8_t io_rd(os_run *r, uint16_t a)
{
    charge(r, 3);
    uint8_t v = (uint8_t)rl_io_read(r->c, r->mem, a, 1);
    charge(r, 1);
    return v;
}

static inline void io_wr(os_run *r, uint16_t a, uint8_t v)
{
    charge(r, 3);
    rl_io_write(r->c, r->mem, a, 1, v);
    charge(r, 1);
}

static inline void push(os_run *r, uint8_t v)
{
    r->mem[0x100u | r->c->s] = v;
    r->c->s--;
}

static inline uint8_t pull(os_run *r)
{
    r->c->s++;
    return r->mem[0x100u | r->c->s];
}

/** @brief Sets Y to status with N and Z as LDY leaves them. */
static inline void set_y(os_run *r, uint8_t status)
{
    r->c->y = status;
    r->c->fn = status >> 7;
    r->c->fz = status == 0;
}

/** @brief ATASCII to the screen code ANTIC shows, and back. */
static inline uint8_t ata_to_int(uint8_t ch)
{
    static const uint8_t add[4] = {0x40, 0xE0, 0xE0, 0x00};
    return (uint8_t)((ch & 0x80u) | ((ch + add[(ch >> 5) & 3u]) & 0x7Fu));
}
static inline uint8_t int_to_ata(uint8_t v)
{
    static const uint8_t add[4] = {0x20, 0x20, 0xC0, 0x00};
    return (uint8_t)((v & 0x80u) | ((v + add[(v >> 5) & 3u]) & 0x7Fu));
}

/** @brief Charges the cycles up to machine cycle until, syncing on the way so interrupts are taken; RL_OK or RL_PENDING. */
int os_wait_until(os_run *r, uint64_t until);
/** @brief Charges n CPU cycles in slices, syncing on the way. */
int os_spend(os_run *r, uint64_t n);
/** @brief Calls the code at target as JSR does (in a host frame); RL_OK when it returned with RTS. */
int os_jsr(os_run *r, uint16_t target);
/** @brief SIOV on the device control block: the status (also in DSTATS). Sets RL_PENDING in *pend when a wait stopped. */
uint8_t os_sio(os_run *r, int *pend);
/** @brief The keyboard: waits for a key (CH) and returns its ATASCII code, or ST_BREAK / ST_EOF in *status. */
int os_key(os_run *r, uint8_t *out, uint8_t *status);

/** @brief CIOV (cio.c). */
int os_ciov(os_run *r);
/** @brief CIOINV: every IOCB closed. */
void os_cio_init(os_run *r);
/** @brief Opens E: on IOCB 0 (cold and warm start). */
int os_open_editor(os_run *r);
/** @brief A handler routine called at its table entry (A, X, ZIOCB as CIO leaves them): Y status, A a byte. */
int os_handler(os_run *r, unsigned dev, unsigned fn);
/** @brief Prints an ATASCII string on the editor (the boot error message). */
int os_print(os_run *r, const char *s);

/** @brief The floating point package routine at pc (fp.c); false when pc is none. */
bool os_fp(os_run *r, uint16_t pc);
/** @brief D: on a DOS 2 disk (dos.c): open, close, get, put, status, special on IOCB index x. */
uint8_t os_dos(os_run *r, unsigned fn, uint8_t x, uint8_t *byte, int *pend);
/** @brief The direct SIO transfer the D: handler and SIOV share: status; reads into or writes from buf. */
uint8_t os_sio_xfer(os_run *r, uint8_t dev, uint8_t cmd, uint16_t aux, uint8_t *buf, uint16_t len, bool write, int *pend);

#endif
