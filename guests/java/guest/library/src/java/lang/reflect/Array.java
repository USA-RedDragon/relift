package java.lang.reflect;

public final class Array {
    private Array() {
    }

    public static Object newInstance(Class componentType, int length) throws NegativeArraySizeException {
        return newInstance(componentType, new int[] {length});
    }

    public static Object newInstance(Class componentType, int[] dimensions)
            throws IllegalArgumentException, NegativeArraySizeException {
        if (componentType == null || dimensions == null) {
            throw new NullPointerException();
        }
        if (componentType == Void.TYPE || dimensions.length == 0 || dimensions.length > 255) {
            throw new IllegalArgumentException();
        }
        return multiNewArray(componentType, dimensions);
    }

    public static int getLength(Object array) throws IllegalArgumentException {
        if (!array.getClass().isArray()) {
            throw new IllegalArgumentException("Argument is not an array");
        }
        return length(array);
    }

    private static native Object multiNewArray(Class componentType, int[] dimensions);

    private static native int length(Object array);
}
