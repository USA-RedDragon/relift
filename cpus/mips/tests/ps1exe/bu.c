/* Authored BIOS card filesystem test. The host runs this PS-EXE in separate
 * processes: create both cards, reopen and erase, then try an empty slot. */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define STUB(name, vec, num) \
    __attribute__((noinline, naked)) static int name(u32 a, u32 b, u32 c, u32 d) \
    { __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #num "\n.set reorder"); }
#define CALL(fn, a, b, c) fn((u32)(a), (u32)(b), (u32)(c), 0)
#define CHECK(n, cond) do { if (!(cond)) return n; } while (0)
#define CREATE(n) (((n) << 16) | 0x203)
STUB(open_event, 0xB0, 0x08)
STUB(test_event, 0xB0, 0x0B)
STUB(enable_event, 0xB0, 0x0C)
STUB(init_card, 0xB0, 0x4A)
STUB(start_card, 0xB0, 0x4B)
STUB(card_read, 0xB0, 0x4F)
STUB(card_write, 0xB0, 0x4E)
STUB(card_info, 0xA0, 0xAB)
STUB(bu_init, 0xA0, 0x55)
STUB(bu_init_alt, 0xA0, 0x70)
STUB(open, 0xA0, 0x00)
STUB(open_alt, 0xB0, 0x32)
STUB(seek, 0xB0, 0x33)
STUB(seek_alt, 0xA0, 0x01)
STUB(read, 0xB0, 0x34)
STUB(read_alt, 0xA0, 0x02)
STUB(write, 0xA0, 0x03)
STUB(write_alt, 0xB0, 0x35)
STUB(console_write, 0xB0, 0x35)
STUB(close, 0xB0, 0x36)
STUB(close_alt, 0xA0, 0x04)
STUB(stop_card, 0xB0, 0x4C)
STUB(format, 0xB0, 0x41)
STUB(first, 0xB0, 0x42)
STUB(next, 0xB0, 0x43)
STUB(rename, 0xB0, 0x44)
STUB(erase, 0xB0, 0x45)
STUB(undelete, 0xB0, 0x46)
STUB(get_errno, 0xB0, 0x54)
STUB(getc_, 0xA0, 0x08)
STUB(putc_, 0xA0, 0x09)

/* Poll both card event classes, including absent/error outcomes. The callback
 * counter also detects duplicate delivery (TestEvent alone coalesces events). */
static u32 events[8], vb;
static volatile u32 done_count, irq_probe, callback_status;
static void done(void)
{
    ++done_count;
    if (irq_probe) {
        CALL(start_card, 0, 0, 0);
        u32 status;
        __asm__ volatile("mfc0 %0, $12\n nop" : "=r"(status));
        callback_status = status;
    }
}

static void critical(u32 op)
{
    register u32 a0 __asm__("$4") = op;
    __asm__ volatile("syscall" : : "r"(a0) : "$2", "memory");
}
static u32 poll(void)
{
    u32 mask = 0;
    for (u32 i = 0; i < 8; ++i)
        mask |= (u32)CALL(test_event, events[i], 0, 0) << i;
    return mask;
}
static void tick(void)
{
    while (!CALL(test_event, vb, 0, 0)) {
    }
}

struct dirent {
    char name[20];
    u32 attr, size, next, head, reserved;
};
static struct dirent dir;
static u8 data[256] __attribute__((aligned(4)));

static int name_is(const char *name)
{
    for (u32 i = 0; i < sizeof dir.name; ++i) {
        if (dir.name[i] != name[i])
            return 0;
        if (!name[i])
            return 1;
    }
    return name[sizeof dir.name] == 0;
}

/* Actual SIO0 exchanges. Read bytes 10..137 are the 128-byte payload. */
static u8 raw[140], raw_data[128];
static int sio_sector(u32 port, u32 sector, const u8 *src)
{
    volatile u8 *const txrx = (volatile u8 *)0x1F801040;
    volatile u16 *const control = (volatile u16 *)0x1F80104A;
    volatile u32 *const stat = (volatile u32 *)0x1F801044;
    u8 checksum = (u8)(sector ^ (sector >> 8));
    *control = 0x40;
    *(volatile u16 *)0x1F801048 = 0x000D;
    *(volatile u16 *)0x1F80104E = 0x0088;
    *control = 3 | (port << 13);
    for (u32 i = 0; i < (src ? 138u : 140u); ++i) {
        u8 tx = i == 0 ? 0x81 : i == 1 ? (src ? 'W' : 'R') : i == 4 ? sector >> 8 : i == 5 ? sector : 0;
        if (src && i >= 6 && i < 134) {
            tx = src[i - 6];
            checksum ^= tx;
        }
        if (src && i == 134)
            tx = checksum;
        *txrx = tx;
        while (!(*stat & 2)) {
        }
        raw[i] = *txrx;
        /* Keep clocks off the wire until the card has pulsed /ACK. */
        for (volatile u32 wait = 0; wait < 140; ++wait) {
        }
    }
    *control = 0;
    if (src)
        return raw[137] == 'G';
    for (u32 i = 10; i < 138; ++i)
        checksum ^= raw[i];
    return raw[8] == (sector >> 8) && raw[9] == (sector & 255) && raw[138] == checksum && raw[139] == 'G';
}

static int raw_sector(u32 port, u32 sector) { return sio_sector(port, sector, 0); }

static int create_saves(void)
{
    CHECK(10, CALL(format, "bu00:", 0, 0) == 1 && poll() == 1);
    CHECK(11, CALL(format, "bu10:", 0, 0) == 1 && poll() == 1);
    int fd = CALL(open, "bu00:HOLE", CREATE(1), 0);
    CHECK(12, fd >= 2 && poll() == 1 && CALL(close, fd, 0, 0) == fd && !poll());
    fd = CALL(open, "bu00:GUARD", CREATE(1), 0);
    CHECK(13, fd >= 2 && poll() == 1 && CALL(close, fd, 0, 0) == fd && !poll());
    CHECK(14, CALL(erase, "bu00:HOLE", 0, 0) == 1 && poll() == 1);
    fd = CALL(open, "bu00:SAVE", CREATE(2), 0);
    CHECK(15, fd >= 2 && poll() == 1);
    CHECK(16, CALL(undelete, "bu00:HOLE", 0, 0) == 0 && poll() == 1);
    CHECK(17, CALL(seek, fd, 8064, 0) == 8064 && !poll());
    for (u32 i = 0; i < sizeof data; ++i)
        data[i] = (u8)(i * 3 + 1);
    CHECK(18, CALL(write, fd, data, sizeof data) == sizeof data && poll() == 1);
    CHECK(19, CALL(seek, fd, 8064, 0) == 8064 && !poll());
    for (u32 i = 0; i < sizeof data; ++i)
        data[i] = 0;
    CHECK(20, CALL(read, fd, data, sizeof data) == sizeof data && poll() == 1);
    for (u32 i = 0; i < sizeof data; ++i)
        CHECK(21, data[i] == (u8)(i * 3 + 1));
    CHECK(22, CALL(close, fd, 0, 0) == fd && !poll());
    CHECK(23, raw_sector(0, 1) && raw[10] == 0x51 && raw[18] == 2 && raw[20] == 'S');
    CHECK(24, raw_sector(0, 127) && raw[10] == 1 && raw[137] == (u8)(127 * 3 + 1));
    CHECK(25, raw_sector(0, 192) && raw[10] == (u8)(128 * 3 + 1));
    CHECK(26, CALL(rename, "bu00:GUARD", "bu00:OTHER", 0) == 1 && poll() == 1);
    CHECK(27, CALL(first, "bu00:*", &dir, 0) == (int)&dir && poll() == 1 && name_is("SAVE") && dir.size == 16384);
    CHECK(28, CALL(next, &dir, 0, 0) == (int)&dir && !poll() && name_is("OTHER"));
    CHECK(29, CALL(next, &dir, 0, 0) == 0 && !poll());
    CHECK(30, CALL(erase, "bu00:OTHER", 0, 0) == 1 && poll() == 1);
    CHECK(31, CALL(undelete, "bu00:OTHER", 0, 0) == 1 && poll() == 1);
    CHECK(32, CALL(erase, "bu00:OTHER", 0, 0) == 1 && poll() == 1);
    fd = CALL(open, "bu10:SAVE", CREATE(15), 0);
    CHECK(33, fd >= 2 && poll() == 1);
    data[0] = 0xD7;
    CHECK(34, CALL(write, fd, data, 128) == 128 && poll() == 1);
    CHECK(35, CALL(close, fd, 0, 0) == fd && !poll());
    CHECK(36, CALL(open, "bu10:FULL", CREATE(1), 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x1C && poll() == 1);
    CHECK(37, raw_sector(1, 64) && raw[10] == 0xD7);
    return 0;
}

static int reopen_saves(void)
{
    int fd = CALL(open, "bu10:SAVE", 1, 0);
    CHECK(40, fd >= 2 && poll() == 1 && CALL(read, fd, data, 128) == 128 && poll() == 1 && data[0] == 0xD7);
    CHECK(41, CALL(close, fd, 0, 0) == fd && !poll());
    fd = CALL(open, "bu00:SAVE", 0x8003, 0);
    CHECK(42, fd >= 2 && poll() == 1);
    CHECK(43, CALL(getc_, fd, 0, 0) == -1 && !poll() && CALL(putc_, 'X', fd, 0) == 0 && !poll());
    CHECK(44, CALL(seek, fd, 8064, 0) == 8064 && !poll());
    tick();
    u32 count = done_count;
    data[0] = 0;
    CHECK(45, CALL(read, fd, data, sizeof data) == 0 && !poll() && done_count == count && data[0] == 0);
    CHECK(46, CALL(read, fd, data, 128) == -1 && CALL(get_errno, 0, 0, 0) == 0x10 && !poll());
    tick();
    CHECK(47, poll() == 0x11 && done_count == count + 1);
    for (u32 i = 0; i < sizeof data; ++i)
        CHECK(48, data[i] == (u8)(i * 3 + 1));
    tick();
    CHECK(49, !poll() && done_count == count + 1);
    data[0] = 0x9B;
    CHECK(50, CALL(seek, fd, 0, 0) == 0 && CALL(write, fd, data, 128) == 0 && !poll());
    tick();
    CHECK(51, poll() == 0x11 && done_count == count + 2);
    CHECK(52, CALL(close, fd, 0, 0) == fd && !poll() && raw_sector(0, 64) && raw[10] == 0x9B);
    CHECK(53, CALL(erase, "bu00:SAVE", 0, 0) == 1 && poll() == 1);
    CHECK(54, CALL(first, "bu00:*", &dir, 0) == 0 && poll() == 1);
    CHECK(55, CALL(erase, "bu10:SAVE", 0, 0) == 1 && poll() == 1);
    return 0;
}

static int missing_card(void)
{
    CHECK(60, CALL(open, "bu10:SAVE", 1, 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x10 && poll() == 2);
    CHECK(61, CALL(open, "bu01:SAVE", 1, 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x10 && poll() == 2);
    CHECK(62, CALL(open, "bu02:SAVE", 1, 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x10 && poll() == 2);
    CHECK(63, CALL(open, "bu03:SAVE", 1, 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x10 && poll() == 2);
    CHECK(64, CALL(format, "bu10:", 0, 0) == 0 && poll() == 2);
    return 0;
}

static int sector_events(void)
{
    tick();
    u32 count = done_count;
    CHECK(70, CALL(card_info, 0, 0, 0) == 1 && !poll() && done_count == count);
    tick();
    CHECK(71, poll() == 0x11 && done_count == count + 1);
    CHECK(72, CALL(card_read, 0, 0, data) == 1 && !poll() && done_count == count + 1);
    tick();
    CHECK(73, poll() == 1 && data[0] == 'M' && data[1] == 'C' && done_count == count + 2);
    data[0] = 0x6B;
    CHECK(74, CALL(card_write, 0, 50, data) == 1 && !poll() && done_count == count + 2);
    tick();
    CHECK(75, poll() == 1 && done_count == count + 3);
    tick();
    CHECK(76, !poll() && done_count == count + 3 && raw_sector(0, 50) && raw[10] == 0x6B);
    CHECK(122, CALL(stop_card, 0, 0, 0) == 1 && CALL(card_info, 0, 0, 0) == 0 && !poll());
    CHECK(123, CALL(bu_init_alt, 0, 0, 0) == 0 && poll() == 1);
    int fd = CALL(open_alt, "bu00:ALIAS", CREATE(1), 0);
    CHECK(124, fd >= 3 && poll() == 1);
    data[0] = 0xA4;
    CHECK(125, CALL(write_alt, fd, data, 128) == 128 && poll() == 1);
    CHECK(126, CALL(seek_alt, fd, 0, 0) == 0 && !poll());
    data[0] = 0;
    CHECK(127, CALL(read_alt, fd, data, 128) == 128 && poll() == 1 && data[0] == 0xA4);
    CHECK(128, CALL(close_alt, fd, 0, 0) == fd && !poll());
    CHECK(129, CALL(erase, "bu00:ALIAS", 0, 0) == 1 && poll() == 1);
    return 0;
}

static int console_fd(void)
{
    int fd = CALL(open, "bu00:TARGET", CREATE(1), 0);
    CHECK(80, fd >= 2 && poll() == 1);
    for (u32 i = 0; i < 128; ++i)
        data[i] = '.';
    /* fd 2 is stderr in relift, not the freshly opened card file. */
    CHECK(81, CALL(console_write, 2, data, 128) == 128 && !poll());
    CHECK(82, CALL(read, fd, data, 128) == 128 && poll() == 1 && data[0] == 0);
    return 0;
}

static int invalidated_write(void)
{
    int fd = CALL(open, "bu00:OLD", CREATE(1) | 0x8000, 0);
    CHECK(83, fd >= 2 && poll() == 1);
    tick();
    data[0] = 0x7A;
    CHECK(84, CALL(write, fd, data, 128) == 0 && !poll());
    CHECK(85, CALL(erase, "bu00:OLD", 0, 0) == 1 && poll() == 1);
    fd = CALL(open, "bu00:NEW", CREATE(1), 0);
    CHECK(86, fd >= 2 && poll() == 1);
    tick();
    u32 events_after = poll();
    CHECK(87, CALL(seek, fd, 0, 0) == 0 && CALL(read, fd, data, 128) == 128 && poll() == 1 && data[0] == 0);
    CHECK(88, events_after == 0x88);
    return 0;
}

static int old_irq(void)
{
    int fd = CALL(open, "bu00:LATCHED", CREATE(1) | 0x8000, 0);
    CHECK(90, fd >= 2 && poll() == 1);
    tick();
    critical(1);
    /* Latch a vblank edge that occurred before the request was queued. */
    while (!(*(volatile u32 *)0x1F801070 & 1)) {
    }
    data[0] = 0x7C;
    CHECK(91, CALL(read, fd, data, 128) == 0 && !poll());
    critical(2);
    tick();
    CHECK(92, !poll() && data[0] == 0x7C);
    tick();
    CHECK(93, poll() == 0x11 && data[0] == 0);
    return 0;
}

static int irq_start(void)
{
    int fd = CALL(open, "bu00:NESTED", CREATE(1) | 0x8000, 0);
    CHECK(94, fd >= 2 && poll() == 1);
    tick();
    irq_probe = 1;
    CHECK(95, CALL(read, fd, data, 128) == 0 && !poll());
    tick();
    CHECK(96, poll() == 0x11 && !(callback_status & 1));
    return 0;
}

static int reinsert(void)
{
    int fd = CALL(open, "bu00:OLDMEDIA", CREATE(1) | 0x8000, 0);
    CHECK(97, fd >= 2 && poll() == 1);
    tick();
    data[0] = 0x8A;
    CHECK(98, CALL(write, fd, data, 128) == 0 && !poll());
    /* Harness detaches and reinserts exactly the same backing buffer here. */
    tick();
    CHECK(99, poll() == 0x22 && raw_sector(0, 64) && raw[10] == 0);
    return 0;
}

static int raw_directory_conflict(int async, int same_name)
{
    raw_data[0] = 0x39;
    CHECK(100, sio_sector(0, 64, raw_data));
    int fd = CALL(open, "bu00:OLD", CREATE(1) | (async ? 0x8000 : 0), 0);
    CHECK(101, fd >= 3 && poll() == 1 && raw_sector(0, 1) && raw[20] == 'O');
    u8 checksum = 0;
    for (u32 i = 0; i < 127; ++i) {
        raw_data[i] = !same_name && i >= 10 && i < 13 ? "NEW"[i - 10] : raw[10 + i];
        checksum ^= raw_data[i];
    }
    raw_data[127] = checksum;
    tick(); /* Discard any ready edge from preparing the raw sectors. */
    tick();
    data[0] = 0x7A;
    if (async)
        CHECK(102, CALL(write, fd, data, 128) == 0 && !poll());
    if (same_name) {
        data[128] = 0x55;
        CHECK(120, sio_sector(0, 64, data + 128));
    }
    CHECK(103, sio_sector(0, 1, raw_data) && !poll());
    if (async) {
        tick();
        CHECK(104, poll() == 0x88);
    } else {
        CHECK(105, CALL(write, fd, data, 128) == -1 && poll() == 8);
    }
    CHECK(106, CALL(get_errno, 0, 0, 0) == 5);
    CHECK(107, CALL(close, fd, 0, 0) == fd && !poll());
    fd = CALL(open, same_name ? "bu00:OLD" : "bu00:NEW", 1, 0);
    CHECK(108, fd >= 3 && poll() == 1 && CALL(read, fd, data, 128) == 128 && poll() == 1);
    CHECK(121, data[0] == (same_name ? 0x55 : 0x39));
    return 0;
}

static int raw_data_conflict(int overlap)
{
    int fd = CALL(open, "bu00:FILE", CREATE(1) | 0x8000, 0);
    CHECK(110, fd >= 3 && poll() == 1);
    tick();
    data[0] = 0x7A;
    data[128] = 0x7B;
    CHECK(111, CALL(write, fd, data, 256) == 0 && !poll());
    raw_data[0] = 0x8C;
    CHECK(112, sio_sector(0, overlap ? 65 : 66, raw_data) && !poll());
    tick();
    CHECK(113, poll() == (overlap ? 0x88 : 0x11));
    if (overlap)
        CHECK(114, CALL(get_errno, 0, 0, 0) == 5);
    CHECK(115, raw_sector(0, 64) && raw[10] == (overlap ? 0 : 0x7A));
    CHECK(116, raw_sector(0, overlap ? 65 : 66) && raw[10] == 0x8C);
    return 0;
}

static int long_name_event(void)
{
    CHECK(117, CALL(open, "bu00:123456789012345678901", CREATE(1), 0) == -1 && CALL(get_errno, 0, 0, 0) == 0x16);
    CHECK(118, poll() == 1 && !poll());
    CHECK(119, CALL(first, "bu00:*", &dir, 0) == 0 && poll() == 1);
    return 0;
}

__attribute__((used)) static void run(u32 phase)
{
    static const u32 spec[] = {4, 0x100, 0x2000, 0x8000};
    for (u32 i = 0; i < 8; ++i) {
        events[i] = (u32)open_event(i < 4 ? 0xF0000011 : 0xF4000001, spec[i & 3], 0x2000, 0);
        CALL(enable_event, events[i], 0, 0);
    }
    CALL(enable_event, open_event(0xF0000011, 4, 0x1000, (u32)done), 0, 0);
    vb = (u32)open_event(0xF2000003, 2, 0x2000, 0);
    CALL(enable_event, vb, 0, 0);
    /* Format is the first unsupported file call on the baseline (RED). */
    u32 err;
    if (phase == 1 && CALL(format, "bu00:", 0, 0) != 1)
        err = 1;
    else {
        poll();
        CALL(init_card, 1, 0, 0);
        CALL(start_card, 0, 0, 0);
        CALL(bu_init, 0, 0, 0);
        err = poll() != (phase >= 3 ? 2 : 1) ? 2 : 0;
        if (!err) {
            if (phase == 1) err = create_saves();
            else if (phase == 2) err = reopen_saves();
            else if (phase == 3) err = missing_card();
            else if (phase == 4) err = console_fd();
            else if (phase == 5) err = invalidated_write();
            else if (phase == 6) err = old_irq();
            else if (phase == 7) err = irq_start();
            else if (phase == 8) err = reinsert();
            else if (phase == 9 || phase == 10 || phase == 14) err = raw_directory_conflict(phase == 10, phase == 14);
            else if (phase == 11 || phase == 12) err = raw_data_conflict(phase == 11);
            else if (phase == 13) err = long_name_event();
        }
        if (!err && phase == 1)
            err = sector_events();
    }
    OUT[0] = err;
    OUT[1] = phase;
    OUT[2] = 0xC0FFEE;
    for (;;) {
    }
}

__attribute__((naked)) void __start(void)
{
    __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n j run\n nop");
}
