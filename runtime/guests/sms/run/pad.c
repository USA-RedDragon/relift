/**
 * @file pad.c
 * @brief The names of the controls a pad's input mask bits stand for, shared
 * by the native program and the WebAssembly host.
 */
#include "smsmain.h"

static const char *const button_names[8] = {"up", "down", "left", "right", "1", "2", NULL, "reset"};

const char *sms_pad_control(sms_system system, const char *start, unsigned bit)
{
    if (system == SMS_SYSTEM_MSX1) {
        static const char *const stick[6] = {"up", "down", "left", "right", "a", "b"};
        if (bit < 6)
            return stick[bit];
        return bit >= 8 && bit < 14 ? stick[bit - 8u] : NULL;
    }
    if (system != SMS_SYSTEM_CV)
        return bit < 8 ? (bit == 6 ? start : button_names[bit]) : NULL;
    static const char *const names[20] = {"up", "down", "left", "right", "fire", "fire2", NULL, NULL, "k0", "k1",
                                          "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9", "kstar", "kpound"};
    return bit < 20 ? names[bit] : NULL;
}

const char *sms_pad_port(sms_system system, unsigned bit)
{
    return system == SMS_SYSTEM_MSX1 && bit >= 8 ? "p2" : "p1";
}
