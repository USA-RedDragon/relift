package java.lang;

public final class Long {
    public static final Class TYPE = Class.getPrimitiveClass("long");
    public static final long MIN_VALUE = 0x8000000000000000L;
    public static final long MAX_VALUE = 0x7fffffffffffffffL;

    private final long value;

    public Long(long value) {
        this.value = value;
    }

    public static String toString(long i, int radix) {
        if (radix < 2 || radix > 36) {
            radix = 10;
        }
        char[] buf = new char[65];
        boolean neg = i < 0;
        int at = 64;
        if (!neg) {
            i = -i;
        }
        while (i <= -radix) {
            buf[at--] = Character.forDigit((int) (-(i % radix)), radix);
            i = i / radix;
        }
        buf[at] = Character.forDigit((int) (-i), radix);
        if (neg) {
            buf[--at] = '-';
        }
        return new String(buf, at, 65 - at);
    }

    public static String toString(long i) {
        return toString(i, 10);
    }

    public static long parseLong(String s, int radix) throws NumberFormatException {
        if (s == null) {
            throw new NumberFormatException("null");
        }
        int n = s.length();
        if (n == 0) {
            throw new NumberFormatException("For input string: \"\"");
        }
        int i = 0;
        boolean neg = false;
        long limit = -MAX_VALUE;
        char first = s.charAt(0);
        if (first == '-' || first == '+') {
            neg = first == '-';
            if (neg) {
                limit = MIN_VALUE;
            }
            i++;
            if (n == 1) {
                throw new NumberFormatException("For input string: \"" + s + "\"");
            }
        }
        long min = limit / radix;
        long r = 0;
        while (i < n) {
            int d = Character.digit(s.charAt(i++), radix);
            if (d < 0 || r < min) {
                throw new NumberFormatException("For input string: \"" + s + "\"");
            }
            r *= radix;
            if (r < limit + d) {
                throw new NumberFormatException("For input string: \"" + s + "\"");
            }
            r -= d;
        }
        return neg ? r : -r;
    }

    public static long parseLong(String s) throws NumberFormatException {
        return parseLong(s, 10);
    }

    public long longValue() {
        return value;
    }

    public int hashCode() {
        return (int) (value ^ (value >>> 32));
    }

    public boolean equals(Object o) {
        return o instanceof Long && ((Long) o).value == value;
    }

    public String toString() {
        return toString(value);
    }
}
