/**
 * @file xbox_int.h
 * @brief The Xbox machine's state, shared by xbox.c (memory and the page
 * allocator), kernel.c (the export dispatch and the kernel data page),
 * table.c (the export table) and the export groups (rtl.c, mm.c, ke.c,
 * hal.c): the argument fetch of a kernel call and the helpers its
 * implementations use.
 */
#ifndef RELIFT_XBOX_INT_H
#define RELIFT_XBOX_INT_H

#include "xbox.h"

/** @brief The guest page. */
#define XB_PAGE 0x1000u
/** @brief The pages of RAM. */
#define XB_PAGES (RL_XBOX_RAM_SIZE / XB_PAGE)
/** @brief The physical pages below the title base the kernel keeps (so no allocation is ever at 0). */
#define XB_LOW_PAGES (RL_XBOX_TITLE_BASE / XB_PAGE)

/** @brief NTSTATUS values. */
#define XB_STATUS_SUCCESS 0x00000000u
#define XB_STATUS_UNSUCCESSFUL 0xC0000001u
#define XB_STATUS_INVALID_PARAMETER 0xC000000Du
#define XB_STATUS_NO_MEMORY 0xC0000017u
#define XB_STATUS_CONFLICTING_ADDRESSES 0xC0000018u
#define XB_STATUS_MEMORY_NOT_ALLOCATED 0xC00000A0u
#define XB_STATUS_BUFFER_TOO_SMALL 0xC0000023u
#define XB_STATUS_FREE_VM_NOT_AT_BASE 0xC000009Fu

/** @brief Page protections and allocation types (xboxkrnl.h). */
#define XB_PAGE_READONLY 0x02u
#define XB_PAGE_READWRITE 0x04u
#define XB_PAGE_EXECUTE_READWRITE 0x40u
#define XB_MEM_COMMIT 0x1000u
#define XB_MEM_RESERVE 0x2000u
#define XB_MEM_DECOMMIT 0x4000u
#define XB_MEM_RELEASE 0x8000u
#define XB_MEM_FREE 0x10000u
#define XB_MEM_PRIVATE 0x20000u
#define XB_MEM_IMAGE 0x1000000u

/** @brief How a physical page is used. */
enum xb_page_kind {
    XB_PG_FREE = 0,
    XB_PG_KERNEL,
    XB_PG_IMAGE,
    XB_PG_CONTIGUOUS,
    XB_PG_SYSTEM,
    XB_PG_VIRTUAL,
    XB_PG_POOL
};

/** @brief An export's calling convention. */
enum xb_conv { XB_NONE = 0, XB_STD, XB_FAST, XB_CDECL, XB_DATA };

/** @brief One row of the export table: name, convention and the bytes of arguments. */
typedef struct xb_export {
    const char *name;
    uint8_t conv;
    uint8_t arg_bytes;
} xb_export;

/** @brief Every export by ordinal (table.c); row 0 is empty. */
extern const xb_export xb_exports[RL_XBOX_ORDINALS + 1];

/** @brief A kernel call in progress: where its arguments are and what it returns. */
typedef struct xb_call {
    rl_ctx *c;
    uint8_t *mem;
    rl_xbox *m;
    uint32_t ordinal;
    /** @brief ESP at entry (the return address). */
    uint32_t esp;
    uint8_t conv;
    /** @brief EAX and EDX on return. */
    uint32_t eax, edx;
} xb_call;

/** @brief A host implementation: RL_OK, or RL_PENDING after a stop or an exit. */
typedef int xb_impl(xb_call *k);

/** @brief The implementations by ordinal (kernel.c gathers them from the groups). */
typedef struct xb_impl_row {
    uint32_t ordinal;
    xb_impl *fn;
} xb_impl_row;

extern const xb_impl_row xb_rtl_impls[];
extern const xb_impl_row xb_mm_impls[];
extern const xb_impl_row xb_ke_impls[];
extern const xb_impl_row xb_hal_impls[];
extern const xb_impl_row xb_ps_impls[];
extern const xb_impl_row xb_interrupt_impls[];
extern const xb_impl_row xb_xc_impls[];

/** @brief The dispatcher's state (ps.c). */
typedef struct xb_sched xb_sched;

typedef struct xb_msr {
    uint32_t id;
    uint64_t value;
} xb_msr;

/** @brief The machine. */
struct rl_xbox {
    rl_vm vm;
    rl_shm ram;
    rl_xbox_sink *sink;
    void *sink_user;
    char last_stop[512];
    uint8_t kind[XB_PAGES];
    uint32_t head[XB_PAGES];
    uint32_t count[XB_PAGES];
    uint8_t persist[XB_PAGES];
    uint8_t irql;
    uint32_t av_saved;
    uint32_t av_mode;
    /** @brief The virtual interrupt time in 100 ns units. */
    uint64_t now;
    /** @brief The system time at boot (100 ns units since 1601). */
    uint64_t sys_base;
    xb_sched *sched;
    uint8_t smc[256];
    uint8_t smc_ver;
    uint8_t eeprom[256];
    /** @brief CR0 to CR4 as the title last wrote them. */
    uint32_t cr[5];
    /** @brief GDTR base and limit, IDTR base and limit, LDTR and TR. */
    uint32_t dt[6];
    /** @brief The PCI configuration address (port 0xCF8). */
    uint32_t pci_addr;
    /** @brief The SMBus controller's registers at 0xC000 (status, control, address, command, data). */
    uint8_t smb[16];
    /** @brief Ports already logged once. */
    uint8_t port_seen[8192];
    bool pci_space_write_logged;
    /** @brief The MSRs the title wrote, including the MTRRs. */
    xb_msr *msrs;
    size_t msr_n, msr_cap;
};

/** @brief The current machine. */
extern rl_xbox *xb_m;

/** @brief Argument i (0 first) of the call: from ECX/EDX for the first two of a fastcall export, else the stack. */
uint32_t xb_arg(const xb_call *k, unsigned i);
/** @brief Sets a 32-bit result. */
static inline void xb_ret(xb_call *k, uint32_t v) { k->eax = v; }
/** @brief Sets a 64-bit result in EDX:EAX. */
static inline void xb_ret64(xb_call *k, uint64_t v)
{
    k->eax = (uint32_t)v;
    k->edx = (uint32_t)(v >> 32);
}
/** @brief Stops the program from inside a call with a report, keeping the summary for rl_xbox_last_stop. */
int xb_stop(xb_call *k, const char *fmt, ...) RL_PRINTF(2, 3);

/** @brief Reads a NUL-terminated guest string of at most cap bytes into out (NUL-terminated). */
size_t xb_cstr(const uint8_t *mem, uint32_t va, char *out, size_t cap);
/** @brief Formats a printf-style guest format with arguments from guest memory at args (each 4 or 8 bytes). */
size_t xb_format(const uint8_t *mem, uint32_t fmt, uint32_t args, char *out, size_t cap);

/** @brief Allocates n contiguous physical pages in [lo, hi] (page numbers), aligned to align pages, top-down when top. */
int64_t xb_pages_alloc(rl_xbox *m, uint32_t n, uint32_t lo, uint32_t hi, uint32_t align, bool top, uint8_t kind);
/** @brief Frees the allocation that starts at page p; returns its page count, 0 when no allocation starts there. */
uint32_t xb_pages_free(rl_xbox *m, uint32_t p, uint8_t kind);
/** @brief The physical page of a RAM address in either view. */
static inline uint32_t xb_page_of(uint32_t va) { return (va & RL_XBOX_PHYS_MASK) / XB_PAGE; }

/** @brief Fills the export table's implementations and the kernel data page. */
void xb_kernel_init(rl_xbox *m);
int xb_smbus_byte(rl_xbox *m, uint8_t addr, uint8_t cmd, bool write, uint32_t *v);

/** @brief Where a thread's KPCR lies in the page of its KTHREAD: FS points there. */
#define XB_KPCR_OFF 0x400u
/** @brief The bytes of a KPCR with its PRCB (xboxkrnl.h). */
#define XB_KPCR_SIZE 0x360u
void xb_sys_install(rl_xbox *m);
int xb_pci_space(xb_call *k);
void xb_sys_remove(void);
uint32_t xb_main_thread(rl_xbox *m, uint32_t stack_base, uint32_t stack_limit, uint32_t tls);
void xb_halt(rl_xbox *m);
void xb_first_thread_returned(rl_xbox *m);
/** @brief Refreshes KeTickCount, KeSystemTime and KeInterruptTime in the data page. */
void xb_time_refresh(rl_xbox *m);
/** @brief The 100 ns intervals since the machine booted. */
uint64_t xb_interrupt_time(const rl_xbox *m);
/** @brief The host's wall time in 100 ns intervals since 1601-01-01 UTC. */
uint64_t xb_system_time(void);

/** @brief Creates the dispatcher's state. */
void xb_sched_init(rl_xbox *m);
/** @brief Frees the dispatcher's state, the threads' fibers and contexts. */
void xb_sched_destroy(rl_xbox *m);
/** @brief The end of a kernel call: advances the clock, fires due timers, runs DPCs, preempts. */
void xb_dispatch_point(rl_xbox *m);
/** @brief The guest address of the calling thread's KTHREAD (the first thread is adopted on first use). */
uint32_t xb_current_kthread(rl_xbox *m);
/** @brief Waits on one dispatcher object with no timeout: RL_OK with the NTSTATUS in *status, or RL_PENDING. */
int xb_wait_one(xb_call *k, uint32_t obj, uint32_t *status);
/** @brief Signals the event at ev and ends the waits it satisfies. */
void xb_set_event(rl_xbox *m, uint32_t ev);

/** @brief Offsets of the exported variables in the kernel data page. */
enum xb_kdata {
    XB_KD_TICK = 0x000,
    XB_KD_SYSTIME = 0x010,
    XB_KD_INTTIME = 0x020,
    XB_KD_TIMEINC = 0x030,
    XB_KD_HWINFO = 0x040,
    XB_KD_KRNLVER = 0x050,
    XB_KD_LAUNCH = 0x060,
    XB_KD_DISKSERIAL = 0x070,
    XB_KD_DISKMODEL = 0x078,
    XB_KD_CACHEPARTS = 0x080,
    XB_KD_SMCVIDEO = 0x084,
    XB_KD_KDENABLED = 0x088,
    XB_KD_KDNOTPRESENT = 0x089,
    XB_KD_IMAGENAME = 0x090,
    XB_KD_EEPROMKEY = 0x0A0,
    XB_KD_HDKEY = 0x0B0,
    XB_KD_SIGKEY = 0x0C0,
    XB_KD_LANKEY = 0x0D0,
    XB_KD_SERIALTEXT = 0x100,
    XB_KD_MODELTEXT = 0x140,
    XB_KD_IMAGETEXT = 0x180,
    XB_KD_ALTKEYS = 0x200,
    XB_KD_PUBKEY = 0x300,
    XB_KD_OBJTYPES = 0x500,
    XB_KD_MISC = 0x800,
    XB_KD_THREAD = 0x1000
};

#endif