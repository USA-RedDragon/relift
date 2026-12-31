static unsigned math_arity(uint32_t op)
{
    switch (op) {
    case 3: return 2;
    case 4: return 2;
    case 5: return 3;
    case 6: return 3;
    case 7: return 2;
    case 8: return 2;
    case 9: return 2;
    case 10: return 2;
    case 11: return 2;
    case 12: return 2;
    case 13: return 2;
    case 14: return 2;
    case 15: return 2;
    case 16: return 2;
    case 17: return 2;
    case 18: return 1;
    case 19: return 2;
    case 20: return 2;
    case 21: return 2;
    case 22: return 3;
    case 23: return 2;
    case 24: return 2;
    case 25: return 2;
    case 26: return 2;
    case 27: return 2;
    case 28: return 2;
    case 29: return 2;
    case 30: return 3;
    default: return 0;
    }
}

static bool math_carry(uint32_t op)
{
    switch (op) {
    case 4: return true;
    case 6: return true;
    default: return false;
    }
}

static bool math_needs_carry(uint32_t op)
{
    switch (op) {
    case 5: return true;
    case 6: return true;
    default: return false;
    }
}

static bool math_eval(uint32_t op, uint64_t v1, uint64_t v2, uint64_t v3, uint32_t *out)
{
    switch (op) {
    case 3: {
        uint64_t v2147483648 = v1 + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 4: {
        uint64_t v2147483648 = v1 + v2;
        uint64_t v2147483649 = v2147483648 >> 32;
        *out = (uint32_t)v2147483649; return true;
    }
    case 5: {
        uint64_t v2147483648 = v1 + v2 + v3;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 6: {
        uint64_t v2147483648 = v1 + v2 + v3;
        uint64_t v2147483649 = v2147483648 >> 32;
        *out = (uint32_t)v2147483649; return true;
    }
    case 7: {
        uint64_t v2147483648 = v1 & v2;
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 8: {
        uint64_t v2147483648 = v1 << (v2 & 31);
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 9: {
        uint64_t v2147483648 = v1 * v2;
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 10: {
        uint64_t v2147483648 = v1 + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 11: {
        uint64_t v2147483648 = v1 >> (v2 & 31);
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 12: {
        uint64_t v2147483648 = (v1 & 65535) | (v2 << 16);
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 13: {
        uint64_t v2147483648 = v1 * v2;
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 14: {
        uint64_t v2147483648 = v1 + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 15: {
        uint64_t v2147483648 = (uint32_t)(v1 << 4) + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 16: {
        uint64_t v2147483648 = (uint32_t)(v1 << 2) + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 17: {
        uint64_t v2147483648 = v2 & 31;
        uint64_t v2147483649 = (v2 >> 16) & 63;
        uint64_t v2147483650 = v2147483649 < 32 - v2147483648 ? v2147483649 : 32 - v2147483648;
        uint64_t v2147483651 = v2147483650 ? UINT64_MAX >> ((64 - v2147483650) & 63) : 0;
        uint64_t v2147483652 = (v1 >> v2147483648) & v2147483651;
        uint64_t v2147483653 = (uint32_t)v2147483652;
        *out = (uint32_t)v2147483653; return true;
    }
    case 18: {
        uint64_t v2147483648 = (v1 & (0ULL - v1)) - 1;
        uint64_t v2147483649 = v2147483648 - ((v2147483648 >> 1) & 0x5555555555555555ULL);
        uint64_t v2147483650 = (v2147483649 & 0x3333333333333333ULL) + ((v2147483649 >> 2) & 0x3333333333333333ULL);
        uint64_t v2147483651 = ((v2147483650 + (v2147483650 >> 4)) & 0x0f0f0f0f0f0f0f0fULL) * 0x0101010101010101ULL >> 56;
        uint64_t v2147483652 = v1 ? v2147483651 : UINT32_MAX;
        *out = (uint32_t)v2147483652; return true;
    }
    case 19: {
        uint64_t v2147483648 = v1 | v2;
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 20: {
        uint64_t v2147483648 = v1 ^ v2;
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 21: {
        uint64_t v2147483648 = (v1) < (v2);
        uint64_t v2147483649 = v2147483648 ? v1 : v2;
        uint64_t v2147483650 = (uint32_t)v2147483649;
        *out = (uint32_t)v2147483650; return true;
    }
    case 22: {
        uint64_t v2147483648 = v1 | (v2 << 32);
        uint64_t v2147483649 = v2147483648 << (v3 & 63);
        *out = (uint32_t)v2147483649; return true;
    }
    case 23: {
        uint64_t v2147483648 = ((1ULL << (v1 & 31)) - 1) << (v2 & 31);
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 24: {
        uint64_t v2147483648 = (v1 ^ 0x80000000u) < (v2 ^ 0x80000000u);
        uint64_t v2147483649 = v2147483648 ? v1 : v2;
        uint64_t v2147483650 = (uint32_t)v2147483649;
        *out = (uint32_t)v2147483650; return true;
    }
    case 25: {
        uint64_t v2147483648 = (v1 ^ 0x80000000u) > (v2 ^ 0x80000000u);
        uint64_t v2147483649 = v2147483648 ? v1 : v2;
        uint64_t v2147483650 = (uint32_t)v2147483649;
        *out = (uint32_t)v2147483650; return true;
    }
    case 26: {
        uint64_t v2147483648 = v1 - v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 27: {
        uint64_t v2147483648 = (uint32_t)(v1 << 3) + v2;
        uint64_t v2147483650 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483650; return true;
    }
    case 28: {
        uint64_t v2147483648 = (v1) > (v2);
        uint64_t v2147483649 = v2147483648 ? v1 : v2;
        uint64_t v2147483650 = (uint32_t)v2147483649;
        *out = (uint32_t)v2147483650; return true;
    }
    case 29: {
        uint64_t v2147483648 = v2 & ~(1ULL << (v1 & 31));
        uint64_t v2147483649 = (uint32_t)v2147483648;
        *out = (uint32_t)v2147483649; return true;
    }
    case 30: {
        uint64_t v2147483648 = v1 | (v2 << 32);
        uint64_t v2147483649 = v2147483648 << (v3 & 63);
        uint64_t v2147483651 = v2147483649 >> 32;
        *out = (uint32_t)v2147483651; return true;
    }
    default: return false;
    }
}
