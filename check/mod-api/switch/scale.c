#include <relift/mod.h>

RL_GUEST_STRUCT(sample, RL_FIELD(0x4, float, scale));

RL_HOOK(main, 0x10, RL_REG(x2, struct sample *, sample)) {
    RL_SET(sample->scale, 1.0f);
}

RL_HOOK_ENTRY(main, 0x30, RL_FARG(0, float, step)) {
    step *= (float)relift_setting_float("scale_factor");
}

RL_HOOK_RETURN(main, 0x30, RL_RET(float, result)) {
    result += 1.0f;
}
