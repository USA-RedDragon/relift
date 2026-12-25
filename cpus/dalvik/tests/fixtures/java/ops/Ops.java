package ops;

/** Pure static methods, one per Dalvik operation, named after the opcode they exercise. */
public final class Ops {
    private Ops() {}

    public static int add_int(int a, int b) { return a + b; }
    public static int sub_int(int a, int b) { return a - b; }
    public static int mul_int(int a, int b) { return a * b; }
    public static int div_int(int a, int b) { return a / b; }
    public static int rem_int(int a, int b) { return a % b; }
    public static int and_int(int a, int b) { return a & b; }
    public static int or_int(int a, int b) { return a | b; }
    public static int xor_int(int a, int b) { return a ^ b; }
    public static int shl_int(int a, int b) { return a << b; }
    public static int shr_int(int a, int b) { return a >> b; }
    public static int ushr_int(int a, int b) { return a >>> b; }

    public static long add_long(long a, long b) { return a + b; }
    public static long sub_long(long a, long b) { return a - b; }
    public static long mul_long(long a, long b) { return a * b; }
    public static long div_long(long a, long b) { return a / b; }
    public static long rem_long(long a, long b) { return a % b; }
    public static long and_long(long a, long b) { return a & b; }
    public static long or_long(long a, long b) { return a | b; }
    public static long xor_long(long a, long b) { return a ^ b; }
    public static long shl_long(long a, int b) { return a << b; }
    public static long shr_long(long a, int b) { return a >> b; }
    public static long ushr_long(long a, int b) { return a >>> b; }

    public static float add_float(float a, float b) { return a + b; }
    public static float sub_float(float a, float b) { return a - b; }
    public static float mul_float(float a, float b) { return a * b; }
    public static float div_float(float a, float b) { return a / b; }
    public static float rem_float(float a, float b) { return a % b; }

    public static double add_double(double a, double b) { return a + b; }
    public static double sub_double(double a, double b) { return a - b; }
    public static double mul_double(double a, double b) { return a * b; }
    public static double div_double(double a, double b) { return a / b; }
    public static double rem_double(double a, double b) { return a % b; }

    public static int neg_int(int a) { return -a; }
    public static int not_int(int a) { return ~a; }
    public static long neg_long(long a) { return -a; }
    public static long not_long(long a) { return ~a; }
    public static float neg_float(float a) { return -a; }
    public static double neg_double(double a) { return -a; }
    public static long int_to_long(int a) { return a; }
    public static float int_to_float(int a) { return a; }
    public static double int_to_double(int a) { return a; }
    public static int long_to_int(long a) { return (int) a; }
    public static float long_to_float(long a) { return a; }
    public static double long_to_double(long a) { return a; }
    public static int float_to_int(float a) { return (int) a; }
    public static long float_to_long(float a) { return (long) a; }
    public static double float_to_double(float a) { return a; }
    public static int double_to_int(double a) { return (int) a; }
    public static long double_to_long(double a) { return (long) a; }
    public static float double_to_float(double a) { return (float) a; }
    public static int int_to_byte(int a) { return (byte) a; }
    public static int int_to_char(int a) { return (char) a; }
    public static int int_to_short(int a) { return (short) a; }

    public static int cmpl_float(float a, float b) { return a > b ? 1 : a == b ? 0 : -1; }
    public static int cmpg_float(float a, float b) { return a < b ? -1 : a == b ? 0 : 1; }
    public static int cmpl_double(double a, double b) { return a > b ? 1 : a == b ? 0 : -1; }
    public static int cmpg_double(double a, double b) { return a < b ? -1 : a == b ? 0 : 1; }
    public static int cmp_long(long a, long b) { return a < b ? -1 : a == b ? 0 : 1; }

    public static int if_eq(int a, int b) { return a == b ? 1 : 0; }
    public static int if_ne(int a, int b) { return a != b ? 1 : 0; }
    public static int if_lt(int a, int b) { return a < b ? 1 : 0; }
    public static int if_ge(int a, int b) { return a >= b ? 1 : 0; }
    public static int if_gt(int a, int b) { return a > b ? 1 : 0; }
    public static int if_le(int a, int b) { return a <= b ? 1 : 0; }
    public static int if_eqz(int a) { return a == 0 ? 1 : 0; }
    public static int if_nez(int a) { return a != 0 ? 1 : 0; }
    public static int if_ltz(int a) { return a < 0 ? 1 : 0; }
    public static int if_gez(int a) { return a >= 0 ? 1 : 0; }
    public static int if_gtz(int a) { return a > 0 ? 1 : 0; }
    public static int if_lez(int a) { return a <= 0 ? 1 : 0; }

    public static int add_int_lit8(int a) { return a + 7; }
    public static int rsub_int_lit8(int a) { return 9 - a; }
    public static int mul_int_lit8(int a) { return a * -3; }
    public static int div_int_lit8(int a) { return a / 5; }
    public static int rem_int_lit8(int a) { return a % -6; }
    public static int and_int_lit8(int a) { return a & 0x5a; }
    public static int or_int_lit8(int a) { return a | -16; }
    public static int xor_int_lit8(int a) { return a ^ 0x33; }
    public static int shl_int_lit8(int a) { return a << 37; }
    public static int shr_int_lit8(int a) { return a >> 9; }
    public static int ushr_int_lit8(int a) { return a >>> 31; }
    public static int add_int_lit16(int a) { return a + 1000; }
    public static int rsub_int(int a) { return 3000 - a; }
    public static int mul_int_lit16(int a) { return a * -1234; }
    public static int div_int_lit16(int a) { return a / 300; }
    public static int rem_int_lit16(int a) { return a % 4096; }
    public static int and_int_lit16(int a) { return a & 0x7ff0; }
    public static int or_int_lit16(int a) { return a | 0x1234; }
    public static int xor_int_lit16(int a) { return a ^ -30000; }
    public static int div_int_lit_zero(int a) { int z = 0; return a / z; }

    public static int const_4() { return -8; }
    public static int const_16() { return -30000; }
    public static int const_32() { return 0x12345678; }
    public static int const_high16() { return 0x7fff0000; }
    public static long const_wide_16() { return -5L; }
    public static long const_wide_32() { return -2000000000L; }
    public static long const_wide() { return 0x123456789abcdef0L; }
    public static long const_wide_high16() { return 0xbff0000000000000L; }
    public static float const_float() { return 3.5f; }
    public static double const_double() { return -0.1; }

    public static int packed_switch(int a) {
        switch (a) {
            case -1: return 10;
            case 0: return 20;
            case 1: return 30;
            case 2: return 40;
            case 3: return 50;
            case 4: return 60;
            default: return -1;
        }
    }

    public static int sparse_switch(int a) {
        switch (a) {
            case -1000000: return 1;
            case -7: return 2;
            case 0: return 3;
            case 12345: return 4;
            case 0x7fffffff: return 5;
            case 0x80000000: return 6;
            default: return 0;
        }
    }

    public static long loop_sum(int n) {
        long s = 0;
        for (int i = 0; i < (n & 0x3ff); i++) {
            s += (long) i * i;
        }
        return s;
    }

    public static double mixed(int a, long b, float c, double d) {
        return a * c + b / (d == 0.0 ? 1.0 : d) - (long) (c * 3.0f);
    }

    public static int wide_moves(long a, long b, int c) {
        long x = a;
        long y = b;
        for (int i = 0; i < (c & 7); i++) {
            long t = x;
            x = y;
            y = t + i;
        }
        return (int) (x ^ (y >>> 32));
    }
}
