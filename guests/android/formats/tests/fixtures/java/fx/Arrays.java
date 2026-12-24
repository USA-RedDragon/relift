package fx;

public final class Arrays {
    private Arrays() {}

    public static int[] ints() {
        return new int[] {1, 2, 3, -4, 100000};
    }

    public static long[] longs() {
        return new long[] {1L, -2L, 0x7fffffffffffffffL};
    }

    public static byte[] bytes() {
        return new byte[] {1, 2, 3, 4, 5, 6, 7, 8, 9};
    }

    public static short[] shorts() {
        return new short[] {1, -2, 300, 4, 5};
    }

    public static char[] chars() {
        return new char[] {'a', 'b', '\u00e9', '\u65e5', 'z'};
    }

    public static boolean[] bools() {
        return new boolean[] {true, false, true, true, false};
    }

    public static float[] floats() {
        return new float[] {1.5f, -2.5f, 3.25f, 4f};
    }

    public static double[] doubles() {
        return new double[] {1.5, -2.5, 3.25, 1e100};
    }

    public static int sum(int[] a, long[] b, byte[] c, short[] d, char[] e, boolean[] f, Object[] g) {
        int r = 0;
        for (int i = 0; i < a.length; i++) r += a[i];
        for (int i = 0; i < b.length; i++) r += (int) b[i];
        for (int i = 0; i < c.length; i++) r += c[i];
        for (int i = 0; i < d.length; i++) r += d[i];
        for (int i = 0; i < e.length; i++) r += e[i];
        for (int i = 0; i < f.length; i++) r += f[i] ? 1 : 0;
        for (int i = 0; i < g.length; i++) r += g[i] == null ? 0 : 1;
        return r;
    }

    public static void store(int[] a, long[] b, byte[] c, short[] d, char[] e, boolean[] f, Object[] g) {
        a[0] = 1;
        b[0] = 2L;
        c[0] = 3;
        d[0] = 4;
        e[0] = 'x';
        f[0] = true;
        g[0] = "s";
    }

    public static int[][] grid(int n) {
        int[][] g = new int[n][n + 1];
        String[] names = new String[] {"a", "b", "c"};
        g[0][0] = names.length;
        return g;
    }
}
