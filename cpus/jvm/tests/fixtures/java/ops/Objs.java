package ops;

/** Static entry points on primitive arguments whose bodies use objects, fields, arrays and calls. Part of relift, MIT. */
public final class Objs {
    int f;
    long lf;
    byte bf;
    char cf;
    short sf;
    boolean zf;
    float ff;
    double df;
    Objs next;

    static int si;
    static long sl;

    private Objs() {}

    int get() { return f * 2; }

    static int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }

    static long mix(int a, long b, float c, double d) { return a + b + (long) c + (long) d; }

    public static int invokestatic(int n) { return fact(n & 15); }

    public static long invoke_wide(int a, long b) { return mix(a, b, a * 0.5f, b * 0.25); }

    public static int invokevirtual(int a) {
        Objs o = new Objs();
        o.f = a;
        return o.get() + 1;
    }

    public static int fields(int a) {
        Objs o = new Objs();
        o.f = a;
        o.bf = (byte) a;
        o.cf = (char) a;
        o.sf = (short) a;
        o.zf = a > 0;
        o.ff = a;
        o.df = a;
        o.lf = a * 3L;
        return o.f + o.bf + o.cf + o.sf + (o.zf ? 1 : 0) + (int) o.ff + (int) o.df + (int) o.lf;
    }

    public static int dup_x1(int a) {
        Objs o = new Objs();
        int r = o.f = a + 1;
        return r + o.f;
    }

    public static long dup2_x1(long a) {
        Objs o = new Objs();
        long r = o.lf = a * 3;
        return r ^ o.lf;
    }

    public static int dup_x2(int a) {
        int[] x = new int[4];
        int r = x[a & 3] = a * 7;
        return r + x[a & 3];
    }

    public static long dup2_x2(long a) {
        long[] x = new long[3];
        long r = x[(int) a & 1] = a + 9;
        return r - x[(int) a & 1] + x.length;
    }

    public static int arrays(int a) {
        byte[] b = new byte[3];
        char[] c = new char[3];
        short[] s = new short[3];
        boolean[] z = new boolean[2];
        float[] f = new float[2];
        double[] d = new double[2];
        b[1] = (byte) a;
        c[1] = (char) a;
        s[1] = (short) a;
        z[1] = a < 0;
        f[1] = a;
        d[1] = a;
        b[2]++;
        c[2] += 3;
        return b[1] + c[1] + s[1] + (z[1] ? 1 : 0) + (int) f[1] + (int) d[1] + b.length + b[2] + c[2];
    }

    public static int statics(int a) {
        si = a;
        sl = a * 5L;
        si += 2;
        return si + (int) sl;
    }

    public static int list(int n) {
        Objs h = null;
        for (int i = 0; i < (n & 31); i++) {
            Objs o = new Objs();
            o.f = i;
            o.next = h;
            h = o;
        }
        int s = 0;
        while (h != null) {
            s += h.f;
            h = h.next;
        }
        return s;
    }

    public static int multianewarray(int a) {
        int[][] m = new int[3][4];
        m[(a & 1) + 1][a & 3] = a;
        Objs[] os = new Objs[2];
        os[1] = new Objs();
        os[1].f = a;
        return m[(a & 1) + 1][a & 3] + m.length + m[2].length + os[1].f + (os[0] == null ? 1 : 0);
    }
}
