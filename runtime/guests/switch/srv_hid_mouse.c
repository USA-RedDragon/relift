/**
 * @file srv_hid_mouse.c
 * @brief The Switch 2 Joy-Con mouse: IHidServer 3110-3113 (Jcms, the Joy-Con mouse sensor) and 3130-3143 (Nmouse,
 * the mouse devices), fed by the host mouse.
 *
 * A game lends hid two transfer memories, InitializeNmouse (3139, 0xC000 bytes) and InitializeJcms (3110, 0x4000
 * bytes), and the SDK then reads them in place; the service owns what is in them. The layouts below were read in the
 * SDK client of a Switch 2 game (nn::hid::detail::NmouseTransferMemoryAccessor, GetJcmsStates and the IHidServer
 * proxy thunks, whose command ids run 3110-3113, 3130-3143 and 3150 in vtable order), and agree with the Switch 2
 * notes of an open recompilation project (facts only).
 *
 * Nmouse block:
 * - 0x0000: 17 entries of {u64 NmouseHandle, u8 valid} (0x10 each);
 * - 0x0220: one ring per entry (0x818 each): the usual hid ring header, then 17 x {u64 seq, 0x70-byte state};
 * - 0x8C40: 17 info entries (0x1C each): u32 NmouseType set @0, u8 valid @4, u32 npad id @8, u8 valid @0xC,
 *   u8 pointer enabled @0x10;
 * - 0x8E68: u8 showing cursor (EnableShowingCursor).
 *
 * NmouseType bits: 0 merged (the mouse the game's merged source types feed), 1 Joy-Con (L), 2 Joy-Con (R),
 * 3 standard (USB) mouse. GetNmouseHandles(npad) lists the entries of that npad whose type set is exactly (R), then
 * exactly (L); GetMergedNmouseHandle takes the first valid entry with bit 0.
 *
 * Jcms block: 16 rings of 0x2C8 at index npad * 2 + type (JcmsHandle = npad | type << 8, npad < 8, type 0 or 1), each
 * 17 x {u64 seq, 0x20-byte state}.
 *
 * The device relift lists: one Joy-Con mouse on player 1's npad (the side from input.joycon_mouse, or the game's
 * merged source types), plus a merged entry when the game's merged source types name that side. It is a mouse that
 * moves as a Joy-Con 2 does: a pointer inside the game's range, moved by the host mouse's relative motion times
 * input.joycon_mouse_speed and placed by SetNmousePointerPosition. It sits on its surface (attribute bit 1) while
 * the window host holds the mouse captured; then the host buttons are its buttons, a click also holds the Joy-Con's
 * own R / ZR (L / ZL for the left one), since on the console a click is that button, and its six-axis sensor reads a
 * Joy-Con lying on its rail.
 */
#include "hid_priv.h"

#include <relift/settings.h>

#include <pthread.h>
#include <string.h>

/** @brief Nmouse block layout. */
enum {
    NM_ENTRIES = 17,
    NM_HANDLES = 0x0000,
    NM_LIFOS = 0x0220,
    NM_LIFO_SIZE = 0x818,
    NM_INFO = 0x8C40,
    NM_INFO_SIZE = 0x1C,
    NM_CURSOR = 0x8E68,
    NM_MIN_SIZE = NM_CURSOR + 1
};

/** @brief Jcms block layout. */
enum {
    JC_LIFOS = 16,
    JC_LIFO_SIZE = 0x2C8,
    JC_MIN_SIZE = JC_LIFOS * JC_LIFO_SIZE
};

/** @brief NmouseType bits. */
enum {
    NM_TYPE_MERGED = 1u << 0,
    NM_TYPE_JOY_LEFT = 1u << 1,
    NM_TYPE_JOY_RIGHT = 1u << 2,
    NM_TYPE_STANDARD = 1u << 3
};

/** @brief Nmouse attribute bit 1: the Joy-Con lies on its surface and tracks (games use it as "mouse mode"). */
#define NM_ATTR_ON_SURFACE (1u << 1)

/**
 * @brief Wheel units per host wheel detent. Inferred, not confirmed: no SDK conversion names the unit; a game that
 * reads the wheel clamps its running sum at +-600, which fits 120 per detent (five detents).
 */
#define NM_WHEEL_DETENT 120

/** @brief The state in the ring (0x70 bytes); the public NmouseState (0x30) copies parts of it. */
typedef struct nm_state {
    /** @brief Not read by the SDK's conversions; left 0. */
    uint64_t unknown0;
    uint64_t sampling_number;
    /** @brief Pointer position inside the pointer range. */
    int32_t x, y;
    /** @brief The pointer range (InitializeNmouse, SetNmousePointerRanges). */
    int32_t range_w, range_h;
    /** @brief Wheel, public +0x20. Inferred: vertical, away from the user positive. */
    int32_t wheel_y;
    int32_t reserved24;
    /** @brief MouseButton bits (left 0, right 1, middle 2, forward 3, back 4). Inferred from the classic mouse. */
    uint32_t buttons;
    /** @brief Attribute bits (NM_ATTR_ON_SURFACE). */
    uint32_t attributes;
    /** @brief Second wheel, public +0x24. Inferred: horizontal, right positive. */
    int32_t wheel_x;
    /** @brief Motion of this sample (only the system NmouseStateWithDelta shows it). */
    int32_t delta_x, delta_y;
    uint8_t rest[0x34];
} nm_state;
_Static_assert(sizeof(nm_state) == 0x70, "nmouse state");
_Static_assert(offsetof(nm_state, buttons) == 0x28, "nmouse buttons");
_Static_assert(offsetof(nm_state, wheel_x) == 0x30, "nmouse wheel b");

/** @brief A Jcms state (0x20 bytes). Only the sampling number is known; the other fields stay 0 (meaning unknown). */
typedef struct jc_state {
    uint64_t unknown0;
    uint64_t sampling_number;
    uint8_t rest[0x10];
} jc_state;
_Static_assert(sizeof(jc_state) == 0x20, "jcms state");

/** @brief What relift keeps about one ring it writes in guest memory. */
typedef struct ring {
    uint64_t tail, count, sampling;
} ring;

static struct {
    hos_tmem *nm_tmem, *jc_tmem;
    uint64_t nm, jc;
    int32_t range_w, range_h;
    uint8_t pointer_type;
    uint32_t merged_types;
    bool cursor;
    uint8_t button_config[3][8];
    /** @brief Listed entries: type set, npad id (or ~0), handle. */
    uint32_t n_listed;
    uint32_t types[2];
    uint32_t npads[2];
    bool pointer_enabled[2];
    ring nm_rings[NM_ENTRIES];
    ring jc_rings[JC_LIFOS];
    bool jc_started[JC_LIFOS];
    double px, py;
    int32_t area[4];
    float restrict_area[4];
    double speed;
    uint32_t side;
    bool classic_active;
} m;

static pthread_mutex_t m_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief Choices of input.joycon_mouse. */
enum { SIDE_AUTO, SIDE_RIGHT, SIDE_LEFT, SIDE_OFF };

static void wr(uint64_t addr, const void *src, uint64_t size) { rl_vm_kernel_write(&hos.vm, addr, src, size); }

static void wr8(uint64_t addr, uint8_t v) { wr(addr, &v, 1); }

static void wr32(uint64_t addr, uint32_t v) { wr(addr, &v, 4); }

static void wr64(uint64_t addr, uint64_t v) { wr(addr, &v, 8); }

/** @brief Appends a state to a ring at base (header 0x20, then 17 x {seq, state}) as the hid rings do (srv_hid_dev.c). */
static void ring_push(ring *r, uint64_t base, void *state, uint64_t size)
{
    uint64_t n = r->sampling + 1;
    memcpy((uint8_t *)state + 8, &n, 8);
    uint64_t target = r->count ? (r->tail + 1) % HID_LIFO_ENTRIES : 0;
    uint64_t e = base + 0x20 + target * (8 + size);
    wr64(e, 2 * n - 1);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    wr(e + 8, state, size);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    wr64(e, 2 * n);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    wr64(base + 0x00, rl_ns_to_ticks(hos_clock_ns()));
    wr64(base + 0x10, target);
    if (r->count < HID_LIFO_ENTRIES - 1)
        r->count++;
    wr64(base + 0x18, r->count);
    r->tail = target;
    r->sampling = n;
}

static void ring_init(ring *r, uint64_t base)
{
    const hid_lifo_header header = { .buffer_count = HID_LIFO_ENTRIES };
    memset(r, 0, sizeof *r);
    wr(base, &header, sizeof header);
}

/** @brief The side (NM_TYPE_JOY_RIGHT or NM_TYPE_JOY_LEFT) the Joy-Con mouse is on, 0 for none. Locked. */
static uint32_t pick_side(void)
{
    switch (m.side) {
    case SIDE_RIGHT:
        return NM_TYPE_JOY_RIGHT;
    case SIDE_LEFT:
        return NM_TYPE_JOY_LEFT;
    case SIDE_OFF:
        return 0;
    default:
        if ((m.merged_types & (NM_TYPE_JOY_LEFT | NM_TYPE_JOY_RIGHT)) == NM_TYPE_JOY_LEFT)
            return NM_TYPE_JOY_LEFT;
        return NM_TYPE_JOY_RIGHT;
    }
}

/** @brief Handle of a listed entry: relift's own numbering (the console's values are not known; the SDK only compares them). */
static uint64_t handle_of(uint32_t i) { return 0x4E4D0000u | (i + 1); }

/** @brief Writes the handle table and the info entries from m.types / m.npads. Locked, with a block. */
static void write_listing(void)
{
    uint8_t zero[NM_INFO_SIZE];
    memset(zero, 0, sizeof zero);
    for (uint32_t i = 0; i < NM_ENTRIES; i++) {
        uint64_t h = m.nm + NM_HANDLES + i * 0x10;
        uint64_t in = m.nm + NM_INFO + i * NM_INFO_SIZE;
        if (i >= m.n_listed) {
            wr64(h, 0);
            wr8(h + 8, 0);
            wr(in, zero, sizeof zero);
            continue;
        }
        wr64(h, handle_of(i));
        wr8(h + 8, 1);
        wr32(in + 0x0, m.types[i]);
        wr8(in + 0x4, 1);
        wr32(in + 0x8, m.npads[i] == ~0u ? 0 : m.npads[i]);
        wr8(in + 0xC, m.npads[i] != ~0u);
        wr8(in + 0x10, m.pointer_enabled[i]);
    }
}

/* A reused handle slot must not expose another device's pointer state or samples. Locked. */
static void relist_slot(uint32_t i, uint32_t type, uint32_t npad)
{
    if (i < m.n_listed && m.types[i] == type && m.npads[i] == npad)
        return;
    /* A replacement is a new reader even if classic keeps capture alive. */
    rl_mouse_hid_clear();
    m.types[i] = type;
    m.npads[i] = npad;
    m.pointer_enabled[i] = false;
    ring_init(&m.nm_rings[i], m.nm + NM_LIFOS + i * NM_LIFO_SIZE);
}

/** @brief Lists the devices for the current side and merged source types. Locked. */
static void relist(void)
{
    if (!m.nm)
        return;
    uint32_t side = pick_side();
    uint32_t n = 0;
    if (side && (m.merged_types & side))
        relist_slot(n++, NM_TYPE_MERGED, ~0u);
    if (side)
        relist_slot(n++, side, HID_ID_PLAYER1);
    for (uint32_t i = n; i < m.n_listed; i++)
        relist_slot(i, 0, 0);
    m.n_listed = n;
    write_listing();
}

/** @brief Tells the input layer whether a guest reads a mouse (Joy-Con mouse listed or the classic mouse active). Locked. */
static void update_wanted(void) { rl_mouse_hid_request(m.n_listed > 0 || m.classic_active); }

static void read_settings(void)
{
    m.side = rl_setting_enum("input.joycon_mouse");
    m.speed = rl_setting_float("input.joycon_mouse_speed");
    if (!(m.speed > 0))
        m.speed = 1.0;
}

static hos_tmem *tmem_of(uint32_t h)
{
    hos_lock();
    hos_tmem *t = (hos_tmem *)(void *)hos_handle_get(h, KOBJ_TRANSFER_MEMORY);
    hos_unlock();
    return t;
}

static void drop_nmouse(void)
{
    if (m.nm_tmem) {
        rl_mouse_hid_clear();
        hos_kobj_unref(&m.nm_tmem->obj);
    }
    m.nm_tmem = NULL;
    m.nm = 0;
    m.n_listed = 0;
}

static void drop_jcms(void)
{
    if (m.jc_tmem)
        hos_kobj_unref(&m.jc_tmem->obj);
    m.jc_tmem = NULL;
    m.jc = 0;
    memset(m.jc_started, 0, sizeof m.jc_started);
}

/** @brief Raw arguments of InitializeNmouse (3139); 3130 sends the same layout with nothing at 0xC. */
typedef struct in_init_nmouse {
    uint8_t pointer_type;
    uint8_t pad[3];
    int32_t w, h;
    uint32_t one;
    uint64_t aruid;
    uint64_t size;
} in_init_nmouse;

static rl_result init_nmouse(rl_ipc_req *r)
{
    in_init_nmouse in;
    if (!rl_srv_in(r, &in, sizeof in) || r->n_in_copy < 1)
        return SF_RESULT_INVALID_HEADER;
    hos_tmem *t = tmem_of(r->in_copy[0]);
    if (!t)
        return KR_INVALID_HANDLE;
    if (t->size < NM_MIN_SIZE) {
        hos_kobj_unref(&t->obj);
        return HID_RESULT_INVALID_BUFFER_SIZE;
    }
    pthread_mutex_lock(&m_lock);
    drop_nmouse();
    read_settings();
    m.nm_tmem = t;
    m.nm = t->addr;
    m.pointer_type = in.pointer_type;
    m.range_w = in.w > 0 ? in.w : 1920;
    m.range_h = in.h > 0 ? in.h : 1080;
    m.px = (float)m.range_w / 2;
    m.py = (float)m.range_h / 2;
    memset(m.area, 0, sizeof m.area);
    uint8_t zero[256];
    memset(zero, 0, sizeof zero);
    for (uint64_t o = 0; o < NM_MIN_SIZE; o += sizeof zero)
        wr(m.nm + o, zero, NM_MIN_SIZE - o < sizeof zero ? NM_MIN_SIZE - o : sizeof zero);
    for (uint32_t i = 0; i < NM_ENTRIES; i++)
        ring_init(&m.nm_rings[i], m.nm + NM_LIFOS + i * NM_LIFO_SIZE);
    m.n_listed = 0;
    relist();
    update_wanted();
    rl_log(RL_LOG_INFO, "hid", "InitializeNmouse: pointer type %u, range %dx%d, %#llx bytes; Joy-Con mouse: %s", in.pointer_type,
           in.w, in.h, (unsigned long long)t->size,
           m.n_listed ? (pick_side() == NM_TYPE_JOY_LEFT ? "left" : "right") : "off");
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_initialize_nmouse(rl_ipc_req *r) { return init_nmouse(r); }

rl_result hid_finalize_nmouse(rl_ipc_req *r)
{
    (void)r;
    pthread_mutex_lock(&m_lock);
    drop_nmouse();
    update_wanted();
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_initialize_jcms(rl_ipc_req *r)
{
    struct {
        uint64_t aruid, size;
    } in;
    if (!rl_srv_in(r, &in, sizeof in) || r->n_in_copy < 1)
        return SF_RESULT_INVALID_HEADER;
    hos_tmem *t = tmem_of(r->in_copy[0]);
    if (!t)
        return KR_INVALID_HANDLE;
    if (t->size < JC_MIN_SIZE) {
        hos_kobj_unref(&t->obj);
        return HID_RESULT_INVALID_BUFFER_SIZE;
    }
    pthread_mutex_lock(&m_lock);
    drop_jcms();
    m.jc_tmem = t;
    m.jc = t->addr;
    uint8_t zero[JC_LIFO_SIZE];
    memset(zero, 0, sizeof zero);
    for (uint32_t i = 0; i < JC_LIFOS; i++) {
        wr(m.jc + i * JC_LIFO_SIZE, zero, sizeof zero);
        ring_init(&m.jc_rings[i], m.jc + i * JC_LIFO_SIZE);
    }
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_finalize_jcms(rl_ipc_req *r)
{
    (void)r;
    pthread_mutex_lock(&m_lock);
    drop_jcms();
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

/** @brief Index of a JcmsHandle (npad | type << 8), or -1 when invalid (npad over 7 or type over 1, as the SDK checks). */
static int jcms_index(uint32_t h)
{
    if ((h & 0xF8u) || (h & 0xFE00u))
        return -1;
    return (int)((h & 0xFFu) * 2 + ((h >> 8) & 1u));
}

static rl_result start_stop_jcms(rl_ipc_req *r, bool start)
{
    struct {
        uint32_t handle, pad;
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    int i = jcms_index(in.handle);
    if (i < 0)
        return HID_RESULT_INVALID_NPAD_ID_TYPE;
    pthread_mutex_lock(&m_lock);
    m.jc_started[i] = start;
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_start_jcms(rl_ipc_req *r) { return start_stop_jcms(r, true); }

rl_result hid_stop_jcms(rl_ipc_req *r) { return start_stop_jcms(r, false); }

static void clamp_pointer(void)
{
    double x0 = 0, y0 = 0, x1 = m.range_w > 0 ? m.range_w - 1 : 0, y1 = m.range_h > 0 ? m.range_h - 1 : 0;
    if (m.area[2] > 0 && m.area[3] > 0) {
        int64_t right = (int64_t)m.area[0] + m.area[2] - 1;
        int64_t bottom = (int64_t)m.area[1] + m.area[3] - 1;
        if (m.area[0] <= x1 && m.area[1] <= y1 && right >= 0 && bottom >= 0) {
            x0 = m.area[0] > 0 ? m.area[0] : 0;
            y0 = m.area[1] > 0 ? m.area[1] : 0;
            x1 = right < x1 ? (double)right : x1;
            y1 = bottom < y1 ? (double)bottom : y1;
        }
    }
    m.px = m.px < x0 ? x0 : m.px > x1 ? x1 : m.px;
    m.py = m.py < y0 ? y0 : m.py > y1 ? y1 : m.py;
}

rl_result hid_set_ranges(rl_ipc_req *r)
{
    struct {
        int32_t w, h;
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    if (in.w > 0 && in.h > 0) {
        m.px = m.px * (float)in.w / (float)(m.range_w ? m.range_w : 1);
        m.py = m.py * (float)in.h / (float)(m.range_h ? m.range_h : 1);
        m.range_w = in.w;
        m.range_h = in.h;
        clamp_pointer();
    }
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_get_ranges(rl_ipc_req *r)
{
    pthread_mutex_lock(&m_lock);
    int32_t *o = rl_ipc_out(r, 8);
    o[0] = m.range_w;
    o[1] = m.range_h;
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

/** @brief SetNmousePointerMovementArea (3134): x, y, width, height in the pointer range; the pointer stays inside. */
rl_result hid_set_movement_area(rl_ipc_req *r)
{
    struct {
        int32_t a[4];
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    memcpy(m.area, in.a, sizeof m.area);
    clamp_pointer();
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_enable_showing_cursor(rl_ipc_req *r)
{
    struct {
        uint8_t on, pad[7];
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    m.cursor = in.on & 1;
    if (m.nm)
        wr8(m.nm + NM_CURSOR, m.cursor);
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

static rl_result set_button_config(rl_ipc_req *r, int which)
{
    struct {
        uint64_t aruid;
        uint8_t config[8];
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    memcpy(m.button_config[which], in.config, 8);
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_button_config_left(rl_ipc_req *r) { return set_button_config(r, 0); }

rl_result hid_button_config_right(rl_ipc_req *r) { return set_button_config(r, 1); }

rl_result hid_button_config_standard(rl_ipc_req *r) { return set_button_config(r, 2); }

rl_result hid_set_merged_source_types(rl_ipc_req *r)
{
    struct {
        uint32_t types, pad;
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    m.merged_types = in.types;
    relist();
    update_wanted();
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

/** @brief Index of a listed handle, or -1. Locked. */
static int listed_index(uint64_t h)
{
    for (uint32_t i = 0; i < m.n_listed; i++)
        if (handle_of(i) == h)
            return (int)i;
    return -1;
}

rl_result hid_set_pointer_position(rl_ipc_req *r)
{
    struct {
        int32_t x, y;
        uint64_t aruid;
        uint64_t handle;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    if (listed_index(in.handle) >= 0) {
        m.px = (float)in.x;
        m.py = (float)in.y;
        clamp_pointer();
    }
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

rl_result hid_enable_pointer(rl_ipc_req *r)
{
    struct {
        uint8_t on, pad[7];
        uint64_t aruid;
        uint64_t handle;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    int i = listed_index(in.handle);
    if (i >= 0) {
        m.pointer_enabled[i] = in.on & 1;
        if (m.nm)
            wr8(m.nm + NM_INFO + (uint64_t)i * NM_INFO_SIZE + 0x10, m.pointer_enabled[i]);
    }
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}

/** @brief RestrictNmousePointer (3142): four floats whose meaning is unknown; kept, with no effect. */
rl_result hid_restrict_pointer(rl_ipc_req *r)
{
    struct {
        float f[4];
        uint64_t aruid;
    } in;
    if (!rl_srv_in(r, &in, sizeof in))
        return SF_RESULT_INVALID_HEADER;
    pthread_mutex_lock(&m_lock);
    memcpy(m.restrict_area, in.f, sizeof m.restrict_area);
    pthread_mutex_unlock(&m_lock);
    return KR_SUCCESS;
}


static int32_t wheel_units(int32_t detents)
{
    int64_t units = (int64_t)detents * NM_WHEEL_DETENT;
    return units < INT32_MIN ? INT32_MIN : units > INT32_MAX ? INT32_MAX : (int32_t)units;
}

bool hid_snapshot(const rl_input_hid_source *source, bool consume, hid_tick *tick)
{
    /* Lock order: HID core -> listing -> published input -> mouse. Holding
       the listing stable across dequeue binds the rail to that exact sample. */
    pthread_mutex_lock(&m_lock);
    tick->rail = !m.n_listed ? HID_RAIL_NONE : pick_side() == NM_TYPE_JOY_LEFT ? HID_RAIL_LEFT : HID_RAIL_RIGHT;
    bool valid = rl_input_hid_snapshot(source, consume, &tick->input, &tick->mouse);
    pthread_mutex_unlock(&m_lock);
    return valid;
}

void hid_nmouse_update(const hid_tick *tick)
{
    const rl_input_pointer *mo = &tick->input.pointer;
    pthread_mutex_lock(&m_lock);
    /* Restart/relist invalidates the native generation under this same lock.
       Reject before moving the cursor or touching any new ring header. */
    if (tick->rail != HID_RAIL_NONE && m.nm && m.n_listed && rl_mouse_hid_current(tick->mouse.generation)) {
        bool on = tick->mouse.captured;
        nm_state st;
        memset(&st, 0, sizeof st);
        st.x = (int32_t)m.px;
        st.y = (int32_t)m.py;
        if (on) {
            int32_t ox = st.x, oy = st.y;
            m.px += mo->dx * m.speed;
            m.py += mo->dy * m.speed;
            clamp_pointer();
            /* Deltas describe the change in the coordinates exposed to the game. */
            st.x = (int32_t)m.px;
            st.y = (int32_t)m.py;
            st.delta_x = st.x - ox;
            st.delta_y = st.y - oy;
            st.wheel_y = wheel_units(mo->wheel);
            st.wheel_x = wheel_units(mo->wheel_x);
            st.buttons = hid_mouse_buttons(mo->buttons);
            st.attributes = NM_ATTR_ON_SURFACE;
        }
        st.range_w = m.range_w;
        st.range_h = m.range_h;
        for (uint32_t i = 0; i < m.n_listed; i++) {
            nm_state e = st;
            ring_push(&m.nm_rings[i], m.nm + NM_LIFOS + i * NM_LIFO_SIZE, &e, sizeof e);
        }
    }
    if (m.jc) {
        for (uint32_t i = 0; i < JC_LIFOS; i++) {
            if (!m.jc_started[i])
                continue;
            jc_state js;
            memset(&js, 0, sizeof js);
            ring_push(&m.jc_rings[i], m.jc + i * JC_LIFO_SIZE, &js, sizeof js);
        }
    }
    pthread_mutex_unlock(&m_lock);
}

void hid_mouse_set_classic(bool active)
{
    pthread_mutex_lock(&m_lock);
    m.classic_active = active;
    update_wanted();
    pthread_mutex_unlock(&m_lock);
}

void hid_mouse_reset(void)
{
    pthread_mutex_lock(&m_lock);
    drop_nmouse();
    drop_jcms();
    memset(&m, 0, sizeof m);
    rl_mouse_hid_request(false);
    pthread_mutex_unlock(&m_lock);
}
