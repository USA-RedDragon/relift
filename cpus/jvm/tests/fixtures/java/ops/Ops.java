package ops;

/** Pure static methods, one per JVM operation, named after the opcode they exercise. Part of relift, MIT. */
public final class Ops {
    private Ops() {}

    public static int iadd(int a, int b) { return a + b; }
    public static int isub(int a, int b) { return a - b; }
    public static int imul(int a, int b) { return a * b; }
    public static int idiv(int a, int b) { return a / b; }
    public static int irem(int a, int b) { return a % b; }
    public static int iand(int a, int b) { return a & b; }
    public static int ior(int a, int b) { return a | b; }
    public static int ixor(int a, int b) { return a ^ b; }
    public static int ishl(int a, int b) { return a << b; }
    public static int ishr(int a, int b) { return a >> b; }
    public static int iushr(int a, int b) { return a >>> b; }

    public static long ladd(long a, long b) { return a + b; }
    public static long lsub(long a, long b) { return a - b; }
    public static long lmul(long a, long b) { return a * b; }
    public static long ldiv(long a, long b) { return a / b; }
    public static long lrem(long a, long b) { return a % b; }
    public static long land(long a, long b) { return a & b; }
    public static long lor(long a, long b) { return a | b; }
    public static long lxor(long a, long b) { return a ^ b; }
    public static long lshl(long a, int b) { return a << b; }
    public static long lshr(long a, int b) { return a >> b; }
    public static long lushr(long a, int b) { return a >>> b; }

    public static float fadd(float a, float b) { return a + b; }
    public static float fsub(float a, float b) { return a - b; }
    public static float fmul(float a, float b) { return a * b; }
    public static float fdiv(float a, float b) { return a / b; }
    public static float frem(float a, float b) { return a % b; }

    public static double dadd(double a, double b) { return a + b; }
    public static double dsub(double a, double b) { return a - b; }
    public static double dmul(double a, double b) { return a * b; }
    public static double ddiv(double a, double b) { return a / b; }
    public static double drem(double a, double b) { return a % b; }

    public static int ineg(int a) { return -a; }
    public static long lneg(long a) { return -a; }
    public static float fneg(float a) { return -a; }
    public static double dneg(double a) { return -a; }
    public static long i2l(int a) { return a; }
    public static float i2f(int a) { return a; }
    public static double i2d(int a) { return a; }
    public static int l2i(long a) { return (int) a; }
    public static float l2f(long a) { return a; }
    public static double l2d(long a) { return a; }
    public static int f2i(float a) { return (int) a; }
    public static long f2l(float a) { return (long) a; }
    public static double f2d(float a) { return a; }
    public static int d2i(double a) { return (int) a; }
    public static long d2l(double a) { return (long) a; }
    public static float d2f(double a) { return (float) a; }
    public static int i2b(int a) { return (byte) a; }
    public static int i2c(int a) { return (char) a; }
    public static int i2s(int a) { return (short) a; }

    public static int lcmp(long a, long b) { return a < b ? -1 : a == b ? 0 : 1; }
    public static int fcmpl(float a, float b) { return a > b ? 1 : 0; }
    public static int fcmpg(float a, float b) { return a < b ? 1 : 0; }
    public static int fcmpl_eq(float a, float b) { return a == b ? 1 : 0; }
    public static int dcmpl(double a, double b) { return a > b ? 1 : 0; }
    public static int dcmpg(double a, double b) { return a < b ? 1 : 0; }
    public static int dcmpg_ge(double a, double b) { return a >= b ? 1 : 0; }

    public static int if_icmpeq(int a, int b) { return a != b ? 1 : 0; }
    public static int if_icmpne(int a, int b) { return a == b ? 1 : 0; }
    public static int if_icmplt(int a, int b) { return a >= b ? 1 : 0; }
    public static int if_icmpge(int a, int b) { return a < b ? 1 : 0; }
    public static int if_icmpgt(int a, int b) { return a <= b ? 1 : 0; }
    public static int if_icmple(int a, int b) { return a > b ? 1 : 0; }
    public static int ifeq(int a) { return a != 0 ? 1 : 0; }
    public static int ifne(int a) { return a == 0 ? 1 : 0; }
    public static int iflt(int a) { return a >= 0 ? 1 : 0; }
    public static int ifge(int a) { return a < 0 ? 1 : 0; }
    public static int ifgt(int a) { return a <= 0 ? 1 : 0; }
    public static int ifle(int a) { return a > 0 ? 1 : 0; }

    public static int iinc(int a) { a += 100; a -= 3; return a; }
    public static int bipush(int a) { return a ^ -100; }
    public static int sipush(int a) { return a + 30000; }
    public static int ldc_int(int a) { return a * 0x12345678; }
    public static float ldc_float(float a) { return a * 3.25f; }
    public static long ldc2_long(long a) { return a ^ 0x123456789abcdefL; }
    public static double ldc2_double(double a) { return a - 0.1; }
    public static int iconsts(int a) { return (a & 5) + (a & 4) - (a | 3) + (a ^ 2) + (a * 1) + (a % -1) + 0; }
    public static long lconsts(long a) { return a + 1L - 0L; }
    public static float fconsts(float a) { return a * 2f + 1f - 0f; }
    public static double dconsts(double a) { return a * 1d + 0d; }
    public static int idiv_zero(int a) { int z = 0; return a / z; }
    public static long lrem_zero(long a) { long z = 0; return a % z; }

    public static int tableswitch(int a) {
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

    public static int lookupswitch(int a) {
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

    public static double dload_1(int a, double d) { return d + a; }
    public static double dload_3(int a, int b, int c, double d) { return d - a - b - c; }
    public static long lstore_0(long a) { a = a * 3 + 1; return a; }
    public static float fstores(float a, float b, int c, float d) { a = b + c; b = a * d; d = a - b; return a + b + d; }
    public static double dstores02(double a, double b) { a = b * 2.0; b = a + 1.0; return a - b; }
    public static double dstores13(int x, double a, double b) { a = b + x; b = a * 0.5; return a + b; }

    public static int dup_store(int a, int b) { int y; return (y = a + b) * y; }
    public static long dup2_store(long a, long b) { long y; return (y = a * b) + y; }

    public static int wide_locals(int a) {
        long l0 = a, l1 = l0 + 1, l2 = l1 + 1, l3 = l2 + 1, l4 = l3 + 1, l5 = l4 + 1, l6 = l5 + 1, l7 = l6 + 1;
        long l8 = l7 + 1, l9 = l8 + 1, l10 = l9 + 1, l11 = l10 + 1, l12 = l11 + 1, l13 = l12 + 1, l14 = l13 + 1;
        long m0 = l14, m1 = m0 + 1, m2 = m1 + 1, m3 = m2 + 1, m4 = m3 + 1, m5 = m4 + 1, m6 = m5 + 1, m7 = m6 + 1;
        long m8 = m7 + 1, m9 = m8 + 1, m10 = m9 + 1, m11 = m10 + 1, m12 = m11 + 1, m13 = m12 + 1, m14 = m13 + 1;
        long n0 = m14, n1 = n0 + 1, n2 = n1 + 1, n3 = n2 + 1, n4 = n3 + 1, n5 = n4 + 1, n6 = n5 + 1, n7 = n6 + 1;
        long n8 = n7 + 1, n9 = n8 + 1, n10 = n9 + 1, n11 = n10 + 1, n12 = n11 + 1, n13 = n12 + 1, n14 = n13 + 1;
        long o0 = n14, o1 = o0 + 1, o2 = o1 + 1, o3 = o2 + 1, o4 = o3 + 1, o5 = o4 + 1, o6 = o5 + 1, o7 = o6 + 1;
        long o8 = o7 + 1, o9 = o8 + 1, o10 = o9 + 1, o11 = o10 + 1, o12 = o11 + 1, o13 = o12 + 1, o14 = o13 + 1;
        long p0 = o14, p1 = p0 + 1, p2 = p1 + 1, p3 = p2 + 1, p4 = p3 + 1, p5 = p4 + 1, p6 = p5 + 1, p7 = p6 + 1;
        long p8 = p7 + 1, p9 = p8 + 1, p10 = p9 + 1, p11 = p10 + 1, p12 = p11 + 1, p13 = p12 + 1, p14 = p13 + 1;
        long q0 = p14, q1 = q0 + 1, q2 = q1 + 1, q3 = q2 + 1, q4 = q3 + 1, q5 = q4 + 1, q6 = q5 + 1, q7 = q6 + 1;
        long q8 = q7 + 1, q9 = q8 + 1, q10 = q9 + 1, q11 = q10 + 1, q12 = q11 + 1, q13 = q12 + 1, q14 = q13 + 1;
        long r0 = q14, r1 = r0 + 1, r2 = r1 + 1, r3 = r2 + 1, r4 = r3 + 1, r5 = r4 + 1, r6 = r5 + 1, r7 = r6 + 1;
        long r8 = r7 + 1, r9 = r8 + 1, r10 = r9 + 1, r11 = r10 + 1, r12 = r11 + 1, r13 = r12 + 1, r14 = r13 + 1;
        long s0 = r14, s1 = s0 + 1, s2 = s1 + 1, s3 = s2 + 1, s4 = s3 + 1, s5 = s4 + 1, s6 = s5 + 1, s7 = s6 + 1;
        long s8 = s7 + 1, s9 = s8 + 1, s10 = s9 + 1, s11 = s10 + 1, s12 = s11 + 1, s13 = s12 + 1, s14 = s13 + 1;
        long t0 = s14, t1 = t0 + 1, t2 = t1 + 1, t3 = t2 + 1, t4 = t3 + 1, t5 = t4 + 1, t6 = t5 + 1, t7 = t6 + 1;
        long t8 = t7 + 1, t9 = t8 + 1, t10 = t9 + 1, t11 = t10 + 1, t12 = t11 + 1, t13 = t12 + 1, t14 = t13 + 1;
        int w = a;
        Object o = null;
        if (o == null) w++;
        float f = a;
        double d = a;
        w += 1000;
        w++;
        f = f * 2f;
        d = d + f;
        return (int) t14 + w + (int) d;
    }
}
