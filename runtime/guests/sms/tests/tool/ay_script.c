/**
 * @file ay_script.c
 * @brief Runs an AY-3-8910 script on the device and prints each sample, for
 * the comparison with ares (check/oracle/ares/ay-compare.py).
 *
 * The script has one event per line: "<clock> a <byte>" (register select),
 * "<clock> w <byte>" (write the selected register), "<clock> r" (read it),
 * "<clock> i <port> <byte>" (the value a read of port 0 or 1 returns) or
 * "<clock> end". Clocks do not decrease. Usage: ay_script < script
 * Each sample line is "<l0> <l1> <l2> <mix>": the three channel levels
 * (0-15, the position of the output in the chip's volume table) and the sum.
 * A write to register 14 or 15 prints "p <port> <value>", a read "r <value>".
 */
#include "ay8910.h"

#include <inttypes.h>
#include <stdio.h>

static sms_ay dev;
static uint8_t input[2] = {0xFF, 0xFF};

static const uint16_t levels[16] = {0x00, 0x03, 0x04, 0x06, 0x09, 0x0D, 0x12, 0x1D, 0x22, 0x37, 0x4D, 0x62, 0x82, 0xA6, 0xD0, 0xFF};

static unsigned level_of(uint16_t v)
{
    for (unsigned i = 0; i < 16; i++)
        if ((uint16_t)(levels[i] << 4) == v)
            return i;
    return 99;
}

static uint8_t read_port(void *user, unsigned port)
{
    (void)user;
    return input[port & 1u];
}

static void write_port(void *user, unsigned port, uint8_t data)
{
    (void)user;
    printf("p %u %u\n", port, data);
}

static void flush(void)
{
    sms_ay_sample s[256];
    size_t n;
    while ((n = sms_ay_drain(&dev, s, 256)) != 0)
        for (size_t i = 0; i < n; i++)
            printf("%u %u %u %u\n", level_of(s[i].ch[0]), level_of(s[i].ch[1]), level_of(s[i].ch[2]), s[i].mix);
}

int main(void)
{
    sms_ay_reset(&dev);
    sms_ay_set_ports(&dev, read_port, write_port, NULL);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        uint64_t t;
        char kind[8];
        unsigned v = 0, w = 0;
        if (sscanf(line, "%" SCNu64 " %7s %u %u", &t, kind, &v, &w) < 2)
            continue;
        while (sms_ay_next(&dev) <= t) {
            sms_ay_catch_up(&dev, sms_ay_next(&dev));
            flush();
        }
        if (kind[0] == 'a')
            sms_ay_write_addr(&dev, t, (uint8_t)v);
        else if (kind[0] == 'w')
            sms_ay_write_data(&dev, t, (uint8_t)v);
        else if (kind[0] == 'r')
            printf("r %u\n", sms_ay_read(&dev, t));
        else if (kind[0] == 'i')
            input[v & 1u] = (uint8_t)w;
    }
    return 0;
}
