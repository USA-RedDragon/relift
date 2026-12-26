/**
 * @file sys_a.c
 * @brief The dispatch of the BSD calls 0 to 249 that sys_a_*.c answer; bsd.c hands every number it does not answer
 * here first. The nocancel variants (numbers above 249) share these handlers through bsd.c's own case labels.
 */
#include "sys_a.h"

int mac_sys_a(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend)
{
    (void)pend;
    switch (nr) {
    case 36:
    case 41:
    case 42:
    case 60:
    case 89:
    case 90:
    case 95:
    case 120:
    case 121:
    case 131:
    case 187:
    case 200:
    case 201:
        return mac_sys_a_fd(c, nr, a, r);
    case 49:
    case 79:
    case 81:
    case 82:
    case 96:
    case 100:
    case 117:
    case 147:
    case 151:
    case 194:
    case 195:
        return mac_sys_a_proc(nr, a, r);
    case 23:
    case 50:
    case 61:
    case 80:
    case 126:
    case 127:
    case 142:
    case 152:
    case 181:
    case 182:
    case 183:
    case 243:
        return mac_sys_a_cred(nr, a, r);
    case 9:
    case 10:
    case 14:
    case 15:
    case 16:
    case 57:
    case 58:
    case 123:
    case 124:
    case 128:
    case 132:
    case 136:
    case 137:
    case 154:
        return mac_sys_a_path(nr, a, r);
    case 234:
    case 235:
    case 236:
    case 237:
    case 238:
    case 239:
    case 240:
    case 241:
        return mac_sys_a_xattr(nr, a, r);
    case 34:
    case 35:
    case 56:
    case 138:
    case 139:
    case 205:
        return mac_sys_a_file(nr, a, r);
    case 65:
    case 73:
    case 75:
    case 78:
    case 203:
    case 204:
        return mac_sys_a_mem(nr, a, r);
    case 18:
    case 157:
    case 158:
    case 188:
    case 189:
    case 190:
    case 191:
    case 192:
    case 196:
        return mac_sys_a_fs(nr, a, r);
    case 26:
    case 51:
    case 55:
    case 67:
    case 68:
    case 85:
    case 122:
    case 140:
    case 155:
    case 159:
    case 161:
    case 164:
    case 165:
    case 167:
    case 177:
    case 178:
    case 179:
    case 180:
    case 185:
    case 186:
    case 248:
        return mac_sys_a_sys(c, nr, a, r);
    case 27:
    case 28:
    case 29:
    case 30:
    case 31:
    case 32:
    case 97:
    case 98:
    case 104:
    case 105:
    case 106:
    case 118:
    case 133:
    case 134:
    case 135:
        return mac_sys_a_sock(c, nr, a, r);
    case 93:
    case 230:
        return mac_sys_a_wait(nr, a, r);
    default:
        return -1;
    }
}
