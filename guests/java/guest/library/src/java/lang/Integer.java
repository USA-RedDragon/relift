package java.lang;

public final class Integer {
    public static final Class TYPE = Class.getPrimitiveClass("int");
    public static final int MIN_VALUE = 0x80000000;
    public static final int MAX_VALUE = 0x7fffffff;

    private final int value;

    public Integer(int value) {
        this.value = value;
    }

    public static String toString(int i, int radix) {
        if (radix < 2 || radix > 36) {
            radix = 10;
        }
        char[] buf = new char[33];
        boolean neg = i < 0;
        int at = 32;
        if (!neg) {
            i = -i;
        }
        while (i <= -radix) {
            buf[at--] = Character.forDigit(-(i % radix), radix);
            i = i / radix;
        }
        buf[at] = Character.forDigit(-i, radix);
        if (neg) {
            buf[--at] = '-';
        }
        return new String(buf, at, 33 - at);
    }

    public static String toString(int i) {
        return toString(i, 10);
    }

    private static String unsigned(int i, int shift) {
        char[] buf = new char[32];
        int at = 32;
        int radix = 1 << shift;
        int mask = radix - 1;
        do {
            buf[--at] = Character.forDigit(i & mask, radix);
            i >>>= shift;
        } while (i != 0);
        return new String(buf, at, 32 - at);
    }

    public static String toHexString(int i) {
        return unsigned(i, 4);
    }

    public static String toOctalString(int i) {
        return unsigned(i, 3);
    }

    public static String toBinaryString(int i) {
        return unsigned(i, 1);
    }

    public static int parseInt(String s, int radix) throws NumberFormatException {
        if (s == null) {
            throw new NumberFormatException("null");
        }
        int n = s.length();
        if (n == 0) {
            throw new NumberFormatException("For input string: \"\"");
        }
        int i = 0;
        boolean neg = false;
        int limit = -MAX_VALUE;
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
        int min = limit / radix;
        int r = 0;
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

    public static int parseInt(String s) throws NumberFormatException {
        return parseInt(s, 10);
    }

    public static Integer valueOf(String s) throws NumberFormatException {
        return new Integer(parseInt(s, 10));
    }

    public int intValue() {
        return value;
    }

    public long longValue() {
        return value;
    }

    public int hashCode() {
        return value;
    }

    public boolean equals(Object o) {
        return o instanceof Integer && ((Integer) o).value == value;
    }

    public String toString() {
        return toString(value);
    }
}
