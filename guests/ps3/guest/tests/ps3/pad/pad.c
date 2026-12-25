/**
 * @file pad.c
 * @brief relift's cellPad test (MIT): initialises the pad library, writes
 * what GetInfo, GetInfo2 and GetCapabilityInfo say of ports 0 and 1, turns
 * press mode on, then reads port 0 once a frame and writes each change of
 * its buttons and of the left stick's direction to /dev_hdd0/tmp/pad.txt,
 * until Start is released or 1500 frames pass. Only changes are written, so
 * the file is the same however fast the frames run.
 */

#include <stdio.h>
#include <string.h>

#include <io/pad.h>
#include <sys/systime.h>
#include <sys/thread.h>

static char out[4096];
static unsigned out_len;

static void put(const char *fmt, unsigned a, unsigned b)
{
    int n = snprintf(out + out_len, sizeof out - out_len, fmt, a, b);
    if (n > 0 && (unsigned)n < sizeof out - out_len)
        out_len += (unsigned)n;
}

static void put_str(const char *fmt, const char *s)
{
    int n = snprintf(out + out_len, sizeof out - out_len, fmt, s);
    if (n > 0 && (unsigned)n < sizeof out - out_len)
        out_len += (unsigned)n;
}

static const char *const names1[8] = {"select", "l3", "r3", "start", "up", "right", "down", "left"};
static const char *const names2[8] = {"l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};

static void put_buttons(unsigned d1, unsigned d2)
{
    unsigned any = 0;
    put("buttons", 0, 0);
    for (unsigned i = 0; i < 8; i++)
        if (d2 & (1u << i)) {
            put_str(" %s", names2[i]);
            any = 1;
        }
    for (unsigned i = 0; i < 8; i++)
        if (d1 & (1u << i)) {
            put_str(" %s", names1[i]);
            any = 1;
        }
    if (!any)
        put(" none", 0, 0);
    put("\n", 0, 0);
}

static const char *direction(unsigned x, unsigned y)
{
    if (y < 0x40)
        return "up";
    if (y > 0xc0)
        return "down";
    if (x < 0x40)
        return "left";
    if (x > 0xc0)
        return "right";
    return "centre";
}

int main(void)
{
    padInfo info;
    padInfo2 info2;
    padCapabilityInfo cap;
    padData d;
    unsigned type = 99;
    unsigned last1 = 0, last2 = 0, started = 0, reads = 0, changes = 0;
    const char *stick = "centre";
    FILE *f;

    put("init %u again %08x\n", (unsigned)ioPadInit(7), (unsigned)ioPadInit(7));
    memset(&info, 0, sizeof info);
    ioPadGetInfo(&info);
    put("info max %u connected %u\n", info.max, info.connected);
    put("port 0 status %u ids %04x", info.status[0], info.vendor_id[0]);
    put(":%04x\n", info.product_id[0], 0);
    put("port 1 status %u\n", info.status[1], 0);
    memset(&info2, 0, sizeof info2);
    ioPadGetInfo2(&info2);
    put("info2 port 0 status %u capability %02x", info2.port_status[0], info2.device_capability[0]);
    put(" type %u setting %u\n", info2.device_type[0], info2.port_setting[0]);
    memset(&cap, 0, sizeof cap);
    put("capability rc %u info %02x\n", (unsigned)ioPadGetCapabilityInfo(0, &cap), cap.info[0]);
    put("port 1 data rc %08x bad port rc %08x\n", (unsigned)ioPadGetData(1, &d), (unsigned)ioPadGetData(7, &d));
    put("press mode set %u reads %u\n", (unsigned)ioPadSetPressMode(0, PAD_PRESS_MODE_ON), (unsigned)ioPadInfoPressMode(0));
    memset(&d, 0, sizeof d);
    put("extra rc %u len %u", (unsigned)ioPadGetDataExtra(0, &type, &d), (unsigned)d.len);
    put(" type %u word1 %04x\n", type, d.button[1]);
    put("buttons at start %04x %04x\n", d.button[2], d.button[3]);
    memset(&d, 0, sizeof d);
    ioPadGetData(0, &d);
    put("unchanged len %u\n", (unsigned)d.len, 0);

    for (unsigned frame = 0; frame < 1500; frame++) {
        memset(&d, 0, sizeof d);
        if (ioPadGetData(0, &d) == 0 && d.len > 0) {
            unsigned d1 = d.button[PAD_BUTTON_OFFSET_DIGITAL1] & 0xff, d2 = d.button[PAD_BUTTON_OFFSET_DIGITAL2] & 0xff;
            const char *s = direction(d.button[PAD_BUTTON_OFFSET_ANALOG_LEFT_X], d.button[PAD_BUTTON_OFFSET_ANALOG_LEFT_Y]);
            reads++;
            if (d1 != last1 || d2 != last2) {
                put_buttons(d1, d2);
                if (d2 & PAD_CTRL_CROSS)
                    put("cross pressure %u len %u\n", d.button[PAD_BUTTON_OFFSET_PRESS_CROSS], (unsigned)d.len);
                if (d2 & PAD_CTRL_L2)
                    put("l2 pressure %u cross %u\n", d.button[PAD_BUTTON_OFFSET_PRESS_L2], d.button[PAD_BUTTON_OFFSET_PRESS_CROSS]);
                changes++;
                if (d1 & PAD_CTRL_START)
                    started = 1;
                else if (started)
                    break;
                last1 = d1;
                last2 = d2;
            }
            if (strcmp(s, stick)) {
                put_str("left stick %s\n", s);
                stick = s;
            }
        }
        sysUsleep(16667);
    }
    put("button changes %u started %u\n", changes, started);
    put("reads with data at least changes %u end %u\n", reads >= changes, (unsigned)ioPadEnd());

    f = fopen("/dev_hdd0/tmp/pad.txt", "wb");
    if (f) {
        fwrite(out, 1, out_len, f);
        fclose(f);
    }
    return 0;
}
