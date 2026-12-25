package java.lang;

public final class String {
    private char[] value;
    private int offset;
    private int count;
    private int hash;

    public String() {
        value = new char[0];
    }

    public String(char[] v) {
        this(v, 0, v.length);
    }

    public String(char[] v, int off, int len) {
        if (off < 0 || len < 0 || off > v.length - len) {
            throw new StringIndexOutOfBoundsException(off);
        }
        value = new char[len];
        System.arraycopy(v, off, value, 0, len);
        count = len;
    }

    public String(String s) {
        value = s.toCharArray();
        count = value.length;
    }

    public String(StringBuffer b) {
        this(b.toString());
    }

    public int length() {
        return count;
    }

    public char charAt(int i) {
        if (i < 0 || i >= count) {
            throw new StringIndexOutOfBoundsException(i);
        }
        return value[offset + i];
    }

    public void getChars(int begin, int end, char[] dst, int at) {
        if (begin < 0 || end > count || begin > end) {
            throw new StringIndexOutOfBoundsException(begin);
        }
        System.arraycopy(value, offset + begin, dst, at, end - begin);
    }

    public char[] toCharArray() {
        char[] c = new char[count];
        System.arraycopy(value, offset, c, 0, count);
        return c;
    }

    public boolean equals(Object o) {
        if (this == o) {
            return true;
        }
        if (!(o instanceof String)) {
            return false;
        }
        String s = (String) o;
        if (s.count != count) {
            return false;
        }
        for (int i = 0; i < count; i++) {
            if (value[offset + i] != s.value[s.offset + i]) {
                return false;
            }
        }
        return true;
    }

    public boolean equalsIgnoreCase(String s) {
        if (s == null || s.count != count) {
            return false;
        }
        for (int i = 0; i < count; i++) {
            char a = Character.toUpperCase(charAt(i));
            char b = Character.toUpperCase(s.charAt(i));
            if (a != b && Character.toLowerCase(a) != Character.toLowerCase(b)) {
                return false;
            }
        }
        return true;
    }

    public int compareTo(String s) {
        int n = count < s.count ? count : s.count;
        for (int i = 0; i < n; i++) {
            char a = value[offset + i];
            char b = s.value[s.offset + i];
            if (a != b) {
                return a - b;
            }
        }
        return count - s.count;
    }

    public int hashCode() {
        int h = hash;
        if (h == 0) {
            for (int i = 0; i < count; i++) {
                h = 31 * h + value[offset + i];
            }
            hash = h;
        }
        return h;
    }

    public boolean startsWith(String p, int at) {
        if (at < 0 || at > count - p.count) {
            return false;
        }
        for (int i = 0; i < p.count; i++) {
            if (value[offset + at + i] != p.value[p.offset + i]) {
                return false;
            }
        }
        return true;
    }

    public boolean startsWith(String p) {
        return startsWith(p, 0);
    }

    public boolean endsWith(String p) {
        return startsWith(p, count - p.count);
    }

    public int indexOf(int ch) {
        return indexOf(ch, 0);
    }

    public int indexOf(int ch, int from) {
        if (from < 0) {
            from = 0;
        }
        for (int i = from; i < count; i++) {
            if (value[offset + i] == ch) {
                return i;
            }
        }
        return -1;
    }

    public int lastIndexOf(int ch) {
        for (int i = count - 1; i >= 0; i--) {
            if (value[offset + i] == ch) {
                return i;
            }
        }
        return -1;
    }

    public int indexOf(String s) {
        return indexOf(s, 0);
    }

    public int indexOf(String s, int from) {
        if (from < 0) {
            from = 0;
        }
        for (int i = from; i <= count - s.count; i++) {
            if (startsWith(s, i)) {
                return i;
            }
        }
        return -1;
    }

    public String substring(int begin) {
        return substring(begin, count);
    }

    public String substring(int begin, int end) {
        if (begin < 0) {
            throw new StringIndexOutOfBoundsException(begin);
        }
        if (end > count) {
            throw new StringIndexOutOfBoundsException(end);
        }
        if (begin > end) {
            throw new StringIndexOutOfBoundsException(end - begin);
        }
        return new String(value, offset + begin, end - begin);
    }

    public String concat(String s) {
        if (s.count == 0) {
            return this;
        }
        char[] c = new char[count + s.count];
        getChars(0, count, c, 0);
        s.getChars(0, s.count, c, count);
        return new String(c);
    }

    public String replace(char from, char to) {
        char[] c = toCharArray();
        for (int i = 0; i < c.length; i++) {
            if (c[i] == from) {
                c[i] = to;
            }
        }
        return new String(c);
    }

    public String toLowerCase() {
        char[] c = toCharArray();
        for (int i = 0; i < c.length; i++) {
            c[i] = Character.toLowerCase(c[i]);
        }
        return new String(c);
    }

    public String toUpperCase() {
        char[] c = toCharArray();
        for (int i = 0; i < c.length; i++) {
            c[i] = Character.toUpperCase(c[i]);
        }
        return new String(c);
    }

    public String trim() {
        int b = 0;
        int e = count;
        while (b < e && charAt(b) <= ' ') {
            b++;
        }
        while (e > b && charAt(e - 1) <= ' ') {
            e--;
        }
        return b > 0 || e < count ? substring(b, e) : this;
    }

    public String toString() {
        return this;
    }

    public native String intern();

    public static String valueOf(Object o) {
        return o == null ? "null" : o.toString();
    }

    public static String valueOf(char[] c) {
        return new String(c);
    }

    public static String valueOf(boolean b) {
        return b ? "true" : "false";
    }

    public static String valueOf(char c) {
        char[] a = new char[1];
        a[0] = c;
        return new String(a);
    }

    public static String valueOf(int i) {
        return Integer.toString(i);
    }

    public static String valueOf(long l) {
        return Long.toString(l);
    }

    public static String valueOf(float f) {
        return Float.toString(f);
    }

    public static String valueOf(double d) {
        return Double.toString(d);
    }
}
