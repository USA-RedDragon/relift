#ifndef RELIFT_GC_TEST_INPUT_WIRE_H
#define RELIFT_GC_TEST_INPUT_WIRE_H

#include <relift/input.h>

static const char input_wire_script[] = "2+1:p2.a,2+1:p2.wii_a,2+1:p2.stick_x=-1,2+1:p2.wii_stick_x=-1";

static inline void input_wire_publish(unsigned frame)
{
    rl_input_snapshot s = {0};
    s.pads[1].connected = true;
    if (frame == 1 || frame == 2) {
        s.pads[1].buttons = 1u << RL_BTN_WEST;
        s.pads[1].lx = 32767;
    }
    rl_input_publish(&s);
}

#endif
