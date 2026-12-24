package fx;

public final class Arith {
    private Arith() {}

    public static int ints(int a, int b) {
        int r = a + b;
        r -= a * b;
        r ^= a / (b | 1);
        r |= a % (b | 1);
        r &= ~b;
        r = (r << 3) + (r >> 2) + (r >>> 1);
        r = -r + 1000 + 100000 - 7;
        return r;
    }

    public static long longs(long a, long b) {
        long r = a + b * 3L;
        r -= a >> 5;
        r ^= a << 7;
        r = r / (b | 1L) + r % (b | 1L);
        r = r >>> 3;
        r += 0x123456789abcdefL;
        r += 70000L;
        return ~r;
    }

    public static float floats(float a, float b) {
        float r = a * b + a / (b + 1.0f) - a % 3.0f;
        return -r + 0.5f;
    }

    public static double doubles(double a, double b) {
        double r = a * b + a / (b + 1.0) - a % 3.0;
        return -r + 0.25;
    }

    public static int convert(long l, float f, double d, int i) {
        int x = (int) l + (int) f + (int) d;
        long y = i + (long) f + (long) d;
        float z = i + (float) l + (float) d;
        double w = i + (double) l + (double) f;
        byte b = (byte) i;
        char c = (char) i;
        short s = (short) i;
        return x + (int) y + (int) z + (int) w + b + c + s;
    }

    public static int compare(long a, long b, float c, float d, double e, double f) {
        int r = 0;
        if (a < b) r += 1;
        if (c < d) r += 2;
        if (c > d) r += 4;
        if (e < f) r += 8;
        if (e >= f) r += 16;
        if (a == b) r += 32;
        if (a != 0) r += 64;
        if (r > 100) r -= 1;
        if (r <= 7) r += 3;
        return r;
    }

    public static int lits(int a) {
        return a * 3 + (a >> 2) + (a << 4) + (a >>> 5) + (a & 0xff) + (a | 0x100) + (a ^ 7) + (a / 5) + (a % 9) + (16 - a);
    }

    public static boolean flags(boolean a, boolean b) {
        return (a && !b) || (!a && b);
    }
}
