package fx;

/** Code that makes javac emit every opcode it can for a CLDC class, for the javap decode oracle. Part of relift, MIT. */
public class Fx implements Runnable {
    interface Shape {
        int area();
    }

    static final class Sq implements Shape {
        int s;

        Sq(int s) {
            this.s = s;
        }

        public int area() {
            return s * s;
        }
    }

    static int counter;
    static long total;
    static Object lock = new Object();
    int field;
    long wide;
    Fx link;

    public void run() {
        counter++;
    }

    static long longValue() {
        return total;
    }

    static double doubleValue() {
        return 2.0;
    }

    static int shapes(Shape s, Object o) {
        int r = s.area();
        if (o instanceof Sq) {
            Sq q = (Sq) o;
            r += q.s;
        }
        return r;
    }

    static void discard() {
        longValue();
        doubleValue();
        shapes(new Sq(2), null);
    }

    static int sync(int a) {
        synchronized (lock) {
            counter += a;
        }
        return counter;
    }

    static void thrower(int a) {
        if (a < 0) {
            throw new IllegalArgumentException("negative");
        }
    }

    static int catcher(int a) {
        try {
            thrower(a);
            return 1;
        } catch (IllegalArgumentException e) {
            return -1;
        } finally {
            counter--;
        }
    }

    static Object refs(Object a, Object b) {
        if (a == b) {
            return null;
        }
        if (a != b && a == null) {
            return b;
        }
        if (b != null) {
            return a;
        }
        return "x";
    }

    static float floats(float a) {
        return a * 2f + 1f - 0f;
    }

    static double doubles(double a) {
        return a * 1d + 0d;
    }

    static long longs(long a) {
        long[] x = {a, a + 1};
        x[0]++;
        x[1] += 5;
        long r = x[0] = a * 3;
        return r + x[1] + 1L - 0L;
    }

    static Object[] arrays(int n) {
        Object[] os = new Object[n];
        String[][] ss = new String[2][n];
        int[][][] cube = new int[2][3][];
        os[0] = ss;
        os[1] = cube;
        char[] cs = {'a', 'b'};
        short[] sh = {1, 2};
        byte[] bs = {3, 4};
        boolean[] zs = {true};
        float[] fs = {1.5f};
        double[] ds = {2.5};
        cs[0] = (char) (cs[1] + sh[0] + bs[1] + (zs[0] ? 1 : 0) + (int) fs[0] + (int) ds[0]);
        sh[1] = (short) cs[0];
        bs[0] = (byte) sh[1];
        return os;
    }

    void instance(int a) {
        Fx f = new Fx();
        f.field = a;
        f.wide = a;
        int r = this.field = a + 1;
        long w = this.wide = a * 2L;
        link = f;
        f.run();
        this.field = r + (int) w + link.field;
    }

    static String constants() {
        String s = "constant";
        int big = 100000;
        long lw = 1234567890123L;
        double dw = 3.25;
        float fw = 9.5f;
        return s + big + lw + dw + fw + 'c' + (byte) 1 + (short) 300;
    }

    static int switches(int a) {
        int r;
        switch (a) {
            case 0: r = 1; break;
            case 1: r = 2; break;
            case 2: r = 3; break;
            case 3: r = 5; break;
            default: r = 0;
        }
        switch (a * 7) {
            case -100: r += 1; break;
            case 7: r += 2; break;
            case 90000: r += 3; break;
            default: r -= 1;
        }
        switch (a + 1) {
            case 2: r *= 2; break;
            default: break;
        }
        return r;
    }

    static int conversions(int i, long l, float f, double d) {
        long a = i;
        float b = i;
        double c = i;
        int e = (int) l;
        float g = l;
        double h = l;
        int j = (int) f;
        long k = (long) f;
        double m = f;
        int n = (int) d;
        long o = (long) d;
        float p = (float) d;
        byte q = (byte) i;
        char r = (char) i;
        short s = (short) i;
        return (int) (a + b + c + e + g + h + j + k + m + n + o + p + q + r + s);
    }

    static int compares(long a, long b, float c, float d, double e, double f) {
        int r = 0;
        if (a < b) r++;
        if (c < d) r++;
        if (c > d) r++;
        if (e < f) r++;
        if (e > f) r++;
        if (r == 0) r--;
        if (r != 1) r--;
        if (r < 2) r--;
        if (r >= 3) r--;
        if (r > 4) r--;
        if (r <= 5) r--;
        int t = r * 2;
        if (r == t) r++;
        if (r != t) r++;
        if (r < t) r++;
        if (r >= t) r++;
        if (r > t) r++;
        if (r <= t) r++;
        return r;
    }

    static long arith(int a, int b, long c, long d, float e, float f, double g, double h) {
        int i = a + b - a * b / (b | 1) % 7 & a ^ b | ~a;
        i = i << b >> a >>> 3;
        i = -i;
        long l = c + d - c * d / (d | 1) % 7 & c ^ d | ~c;
        l = l << a >> b >>> 3;
        l = -l;
        float x = e + f - e * f / f % 3f;
        x = -x;
        double y = g + h - g * h / h % 3.0;
        y = -y;
        return i + l + (long) x + (long) y;
    }

    static int locals(int a0, int a1, int a2, int a3) {
        int a4 = a0 + a1;
        long l5 = a4;
        float f7 = a2;
        double d8 = a3;
        Object o10 = null;
        a0 = a1;
        a1 = a2;
        a2 = a3;
        a3 = a4;
        long l0 = l5;
        float f1 = f7;
        double d2 = d8;
        Object o3 = o10;
        return a0 + a1 + a2 + a3 + (int) l0 + (int) f1 + (int) d2 + (o3 == null ? 0 : 1);
    }

    static int locals2(long l0, long l2) {
        double d0 = l0;
        double d2 = l2;
        float f0 = l0;
        float f1 = 1;
        float f2 = 2;
        float f3 = 3;
        Object o0 = null, o1 = o0, o2 = o1, o3 = o2;
        double d1 = d0 + d2;
        long l1 = l0 + l2;
        return (int) (d1 + l1 + f0 + f1 + f2 + f3) + (o3 == null ? 0 : 1);
    }

    static int locals3(double d0, double d2) {
        long a = (long) d0;
        long b = (long) d2;
        double c = d0 + d2;
        double e = c;
        return (int) (a + b + c + e);
    }

    static int locals4(float f0, float f1, float f2, float f3) {
        return (int) (f0 + f1 + f2 + f3);
    }

    static int locals5(Object o0, Object o1, Object o2, Object o3) {
        return (o0 == o1 ? 1 : 0) + (o2 == o3 ? 1 : 0);
    }

    static int loop(int n) {
        int s = 0;
        for (int i = 0; i < n; i++) {
            s += i;
            s -= 1;
            s += 200;
        }
        return s;
    }
}
