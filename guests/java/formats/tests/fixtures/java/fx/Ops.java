package fx;

public class Ops implements Runnable {
    static final long BIG = 0x123456789abcdefL;
    static int counter;
    private double d = 1.5;
    protected float f = -2.25f;
    char c = 'x';
    String s = "h\u00e9llo";

    static { counter = 7; }

    public void run() { counter++; }

    int sw(int k) {
        switch (k) { case 1: return 10; case 2: return 20; case 3: return 30; default: return -1; }
    }

    int sparse(int k) {
        switch (k) { case -1000: return 1; case 5: return 2; case 99999: return 3; default: return 0; }
    }

    synchronized long mix(long a, int b) {
        try { return a / b; } catch (ArithmeticException e) { return -1; } finally { counter--; }
    }

    double arr(int n) {
        double[] x = new double[n];
        int[][] y = new int[n][2];
        for (int i = 0; i < n; i++) { x[i] = i * d; y[i][1] = i; }
        return x.length > 0 ? x[n - 1] + y[n - 1][1] : 0;
    }

    Object inner() {
        return new Object() { public String toString() { return "anon" + c; } };
    }

    static class Nested { int v = 3; }
}
