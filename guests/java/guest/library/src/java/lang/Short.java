package java.lang;

public final class Short {
    public static final Class TYPE = Class.getPrimitiveClass("short");
    public static final short MIN_VALUE = -32768;
    public static final short MAX_VALUE = 32767;

    private final short value;

    public Short(short value) {
        this.value = value;
    }

    public short shortValue() {
        return value;
    }

    public int hashCode() {
        return value;
    }

    public boolean equals(Object o) {
        return o instanceof Short && ((Short) o).value == value;
    }

    public String toString() {
        return Integer.toString(value);
    }
}
