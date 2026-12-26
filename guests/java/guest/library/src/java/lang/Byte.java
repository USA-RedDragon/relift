package java.lang;

public final class Byte {
    public static final Class TYPE = Class.getPrimitiveClass("byte");
    public static final byte MIN_VALUE = -128;
    public static final byte MAX_VALUE = 127;

    private final byte value;

    public Byte(byte value) {
        this.value = value;
    }

    public byte byteValue() {
        return value;
    }

    public int hashCode() {
        return value;
    }

    public boolean equals(Object o) {
        return o instanceof Byte && ((Byte) o).value == value;
    }

    public String toString() {
        return Integer.toString(value);
    }
}
