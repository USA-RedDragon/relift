public class Wide {
    static long fact(int n) {
        long r = 1;
        for (int i = 2; i <= n; i++) {
            r *= i;
        }
        return r;
    }

    static double horner(double[] c, double x) {
        double r = 0;
        for (int i = c.length - 1; i >= 0; i--) {
            r = r * x + c[i];
        }
        return r;
    }

    public static void main(String[] args) {
        long[] ls = {0L, 1L, -1L, 9223372036854775807L, -9223372036854775808L, 1234567890123L, -42L};
        for (int i = 0; i < ls.length; i++) {
            for (int j = 0; j < ls.length; j++) {
                long x = ls[i];
                long y = ls[j];
                String d = y == 0 ? "-" : (x / y) + " " + (x % y);
                System.out.println(x + " " + y + ": " + (x + y) + " " + (x - y) + " " + (x * y) + " " + d + " "
                    + (x << (int) y) + " " + (x >> 5) + " " + (x >>> 7) + " " + (x < y) + " " + (x == y));
            }
        }
        System.out.println(fact(20));
        float[] fs = {0.0f, -0.0f, 1.0f, -1.5f, 3.14159f, 1.0e10f, 1.0e-10f, 0.1f, 100.0f, 1234567.0f, 0.001f,
            1.0f / 3.0f, 16777216.0f};
        for (int i = 0; i < fs.length; i++) {
            float f = fs[i];
            System.out.println(f + " " + (f * 2) + " " + (f / 3) + " " + (int) f + " " + (long) f + " " + (double) f);
        }
        double[] ds = {0.0, -0.0, 1.0, -2.5, Math.PI, 1.0e100, 1.0e-100, 0.1, 1.0e7, 9999999.0, 0.001, 0.0001,
            123456789.125, 1.0 / 3.0, 2.0 / 3.0, 4.9e-324, 1.7976931348623157e308};
        for (int i = 0; i < ds.length; i++) {
            double d = ds[i];
            System.out.println(d + " " + (d + 1) + " " + (d * d) + " " + (float) d + " " + (int) d + " " + (long) d);
        }
        double z = 0.0;
        System.out.println((1 / z) + " " + (-1 / z) + " " + (z / z) + " " + (int) (z / z) + " " + (long) (1 / z));
        System.out.println((int) 3.99e10 + " " + (int) -3.99e10 + " " + (long) 1e30);
        System.out.println(5.5 % 2.0 + " " + (-5.5f % 2.0f) + " " + Math.sqrt(2.0) + " " + Math.floor(-2.5)
            + " " + Math.ceil(-2.5));
        System.out.println(horner(new double[] {1, 2, 3}, 0.5));
        float nan = 0.0f / 0.0f;
        System.out.println((nan < 1) + " " + (nan > 1) + " " + (nan == nan) + " " + (nan != nan));
        System.out.println(Double.doubleToLongBits(1.0) + " " + Float.floatToIntBits(-2.0f));
        System.out.println(Math.max(-0.0, 0.0) + " " + Math.min(-0.0f, 0.0f) + " " + Math.max(nan, 1.0f));
        System.out.println(Long.parseLong("-9223372036854775808") + " " + Long.toString(255L, 16));
    }
}
