package java.lang;

public final class Class {
    private Class() {
    }

    public static native Class forName(String name) throws ClassNotFoundException;

    public native Object newInstance() throws InstantiationException, IllegalAccessException;

    public native boolean isInstance(Object o);

    public native boolean isInterface();

    public native boolean isArray();

    public native boolean isPrimitive();

    static native Class getPrimitiveClass(String name);

    public native String getName();

    public String toString() {
        return (isInterface() ? "interface " : (isPrimitive() ? "" : "class ")) + getName();
    }
}
