typedef unsigned int u32;
typedef unsigned char u8;
#define OUT ((volatile u32 *)0x1F801000)
#define BIOS(name, vec, fn) \
    __attribute__((noinline, naked)) static int name(u32 a, u32 b, u32 c) \
    { __asm__ volatile(".set noreorder\n li $10," #vec "\n jr $10\n li $9," #fn "\n.set reorder"); }
#define CALL(fn, a, b, c) fn((u32)(a), (u32)(b), (u32)(c))
#define ONE(fn, a) CALL(fn, a, 0, 0)
#define CHECK(n, cond) do { if (!(cond)) return n; } while (0)
BIOS(init, 0xB0, 0x4A)
BIOS(start, 0xB0, 0x4B)
BIOS(bu_init, 0xA0, 0x55)
BIOS(info, 0xB0, 0x4D)
BIOS(raw_write, 0xB0, 0x4E)
BIOS(raw_read, 0xB0, 0x4F)
BIOS(new_card, 0xB0, 0x50)
BIOS(chan, 0xB0, 0x58)
BIOS(status, 0xB0, 0x5C)
BIOS(wait, 0xB0, 0x5D)
BIOS(load, 0xA0, 0xAC)
BIOS(auto_format, 0xA0, 0xAD)
BIOS(ack, 0xA0, 0xAF)
BIOS(find_set, 0xC0, 0x1A)
BIOS(find_get, 0xC0, 0x1D)
BIOS(open, 0xA0, 0x00)
BIOS(first, 0xB0, 0x42)
BIOS(next, 0xB0, 0x43)
BIOS(erase, 0xB0, 0x45)
BIOS(restore, 0xB0, 0x46)
BIOS(open_event, 0xB0, 0x08)
BIOS(enable_event, 0xB0, 0x0C)
BIOS(test_event, 0xB0, 0x0B)

static u8 frame[128];
static u32 dir[10];

static int test(u32 phase)
{
    ONE(init, 0);
    ONE(start, 0);
    if (phase == 1) {
        CHECK(1, ONE(find_get, 0) == 0);
        CHECK(2, CALL(open, "bu00:old-a", 0x10203, 0) >= 3);
        CHECK(3, CALL(open, "bu00:old-b", 0x10203, 0) >= 3);
        CHECK(4, CALL(open, "bu00:live", 0x10203, 0) >= 3);
        CHECK(5, ONE(erase, "bu00:old-a") == 1 && ONE(erase, "bu00:old-b") == 1);
        ONE(find_set, 1);
        CHECK(6, ONE(find_get, 0) == 1);
        CHECK(7, CALL(first, "bu00:*", dir, 0) == (int)(u32)dir && ((u8 *)dir)[4] == 'a');
        CHECK(8, ONE(next, dir) == (int)(u32)dir && ((u8 *)dir)[4] == 'b' && ONE(next, dir) == 0);
        CHECK(9, CALL(open, "bu00:old-a", 1, 0) == -1 && CALL(open, "bu00:live", 1, 0) >= 3);
        CHECK(10, ONE(restore, "bu00:old-a") == 1);
        ONE(find_set, 0);
        CHECK(11, ONE(find_get, 0) == 0 && CALL(first, "bu00:*", dir, 0) == (int)(u32)dir && ((u8 *)dir)[4] == 'a');
    } else if (phase == 2) {
        int ev = CALL(open_event, 0xF4000001, 4, 0x2000);
        ONE(enable_event, ev);
        CHECK(12, ONE(info, 16) == 1);
        CHECK(13, ONE(status, 1) == 8 && ONE(status, 0) == 1);
        CHECK(14, ONE(wait, 1) == 0x11 && ONE(status, 0) == 1 && ONE(chan, 0) == 16);
        CHECK(15, ONE(info, 0) == 1 && ONE(status, 0) == 8 && ONE(test_event, ev) == 0);
        CHECK(16, ONE(wait, 0) == 1 && ONE(chan, 0) == 0 && ONE(test_event, ev) == 1);
        CHECK(17, CALL(raw_read, 0, 0, frame) == 1 && ONE(wait, 0) == 0x21);
        ONE(new_card, 0);
        CHECK(18, CALL(raw_read, 0, 0, frame) == 1 && ONE(status, 0) == 2 && ONE(wait, 0) == 1 && frame[0] == 'M');
        CHECK(19, CALL(raw_read, 0, 0, frame) == 1 && ONE(wait, 0) == 0x21);
        ONE(new_card, 0);
        frame[0] = 0x75;
        CHECK(20, CALL(raw_write, 0, 63, frame) == 1 && ONE(status, 0) == 4 && ONE(wait, 0) == 1);
    } else if (phase == 3) {
        CHECK(21, ONE(ack, 16) == 0 && ONE(ack, 0) == 1);
        CHECK(22, CALL(raw_read, 0, 63, frame) == 1 && ONE(wait, 0) == 1 && frame[0] == 'M' && frame[1] == 'C');
        CHECK(23, ONE(load, 0) == 1 && ONE(status, 0) == 2 && ONE(wait, 0) == 1);
    } else if (phase == 4) {
        ONE(auto_format, 1);
        ONE(bu_init, 0);
        CHECK(24, ONE(load, 0) == 1 && ONE(status, 0) == 2 && ONE(wait, 0) == 0x21);
        ONE(auto_format, 1);
        CHECK(25, ONE(load, 0) == 1 && ONE(status, 0) == 2 && ONE(wait, 0) == 1);
        CHECK(26, CALL(raw_read, 0, 0, frame) == 1 && ONE(wait, 0) == 1 && frame[0] == 'M' && frame[1] == 'C');
        CHECK(27, CALL(raw_read, 0, 36, frame) == 1 && ONE(wait, 0) == 1 && frame[0] == 0xCC);
    } else {
        ONE(auto_format, 1);
        CHECK(28, ONE(load, 0) == 1 && ONE(status, 0) == 2 && ONE(wait, 0) == 0x11);
        CHECK(29, ONE(load, 0) == 1 && ONE(wait, 0) == 1);
    }
    return 0;
}

void entry(u32 phase)
{
    OUT[0] = (u32)test(phase);
    OUT[1] = phase;
    OUT[2] = 0xC0FFEE;
    for (;;) {}
}

__attribute__((naked)) void __start(void)
{
    __asm__ volatile("lui $sp, 0x801f\n ori $sp, $sp, 0xff00\n j entry\n nop");
}
