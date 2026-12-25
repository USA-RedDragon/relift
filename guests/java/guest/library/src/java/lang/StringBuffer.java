package java.lang;

public final class StringBuffer {
    private char[] value;
    private int count;

    public StringBuffer() {
        this(16);
    }

    public StringBuffer(int capacity) {
        value = new char[capacity];
    }

    public StringBuffer(String s) {
        this(s.length() + 16);
        append(s);
    }

    public int length() {
        return count;
    }

    public int capacity() {
        return value.length;
    }

    private void grow(int need) {
        if (need > value.length) {
            int n = value.length * 2 + 2;
            if (n < need) {
                n = need;
            }
            char[] c = new char[n];
            System.arraycopy(value, 0, c, 0, count);
            value = c;
        }
    }

    public void ensureCapacity(int n) {
        grow(n);
    }

    public void setLength(int n) {
        if (n < 0) {
            throw new StringIndexOutOfBoundsException(n);
        }
        grow(n);
        for (int i = count; i < n; i++) {
            value[i] = 0;
        }
        count = n;
    }

    public char charAt(int i) {
        if (i < 0 || i >= count) {
            throw new StringIndexOutOfBoundsException(i);
        }
        return value[i];
    }

    public void setCharAt(int i, char c) {
        if (i < 0 || i >= count) {
            throw new StringIndexOutOfBoundsException(i);
        }
        value[i] = c;
    }

    public StringBuffer append(String s) {
        if (s == null) {
            s = "null";
        }
        int n = s.length();
        grow(count + n);
        s.getChars(0, n, value, count);
        count += n;
        return this;
    }

    public StringBuffer append(Object o) {
        return append(String.valueOf(o));
    }

    public StringBuffer append(StringBuffer b) {
        return append(String.valueOf(b));
    }

    public StringBuffer append(char[] c) {
        grow(count + c.length);
        System.arraycopy(c, 0, value, count, c.length);
        count += c.length;
        return this;
    }

    public StringBuffer append(char c) {
        grow(count + 1);
        value[count++] = c;
        return this;
    }

    public StringBuffer append(boolean b) {
        return append(String.valueOf(b));
    }

    public StringBuffer append(int i) {
        return append(Integer.toString(i));
    }

    public StringBuffer append(long l) {
        return append(Long.toString(l));
    }

    public StringBuffer append(float f) {
        return append(Float.toString(f));
    }

    public StringBuffer append(double d) {
        return append(Double.toString(d));
    }

    public StringBuffer insert(int at, String s) {
        if (at < 0 || at > count) {
            throw new StringIndexOutOfBoundsException(at);
        }
        if (s == null) {
            s = "null";
        }
        int n = s.length();
        grow(count + n);
        System.arraycopy(value, at, value, at + n, count - at);
        s.getChars(0, n, value, at);
        count += n;
        return this;
    }

    public StringBuffer insert(int at, char c) {
        return insert(at, String.valueOf(c));
    }

    public StringBuffer insert(int at, int i) {
        return insert(at, Integer.toString(i));
    }

    public StringBuffer delete(int start, int end) {
        if (end > count) {
            end = count;
        }
        if (start < 0 || start > end) {
            throw new StringIndexOutOfBoundsException(start);
        }
        System.arraycopy(value, end, value, start, count - end);
        count -= end - start;
        return this;
    }

    public StringBuffer deleteCharAt(int i) {
        if (i < 0 || i >= count) {
            throw new StringIndexOutOfBoundsException(i);
        }
        return delete(i, i + 1);
    }

    public StringBuffer reverse() {
        for (int i = 0, j = count - 1; i < j; i++, j--) {
            char t = value[i];
            value[i] = value[j];
            value[j] = t;
        }
        return this;
    }

    public String toString() {
        return new String(value, 0, count);
    }
}
