package fx;

public final class Flow {
    private Flow() {}

    public static int tryCatch(String s) {
        try {
            return Integer.parseInt(s);
        } catch (NumberFormatException e) {
            return -1;
        } catch (RuntimeException e) {
            return -2;
        }
    }

    public static int tryFinally(int[] a) {
        int r = 0;
        try {
            r = a[0] / a[1];
        } finally {
            r += 100;
        }
        return r;
    }

    public static int multi(Object o) {
        try {
            return ((String) o).length();
        } catch (ClassCastException | NullPointerException e) {
            return -1;
        } finally {
            Counter.hits++;
        }
    }

    public static void sync(Object lock) {
        synchronized (lock) {
            Counter.hits++;
        }
    }

    public static void thrower(int x) throws Exception {
        if (x < 0) throw new IllegalArgumentException("neg");
        if (x == 0) throw new Exception("zero");
    }

    public static int loops(int n) {
        int r = 0;
        for (int i = 0; i < n; i++) {
            if (i % 2 == 0) continue;
            r += i;
            if (r > 1000) break;
        }
        while (n > 0) {
            n -= 3;
            r++;
        }
        do {
            r--;
        } while (r > 5);
        return r;
    }

    static final class Counter {
        static int hits;
    }
}
