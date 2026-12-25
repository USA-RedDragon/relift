package java.lang;

import java.io.PrintStream;

public final class System {
    public static final PrintStream out = new PrintStream(new StdStream(1));
    public static final PrintStream err = new PrintStream(new StdStream(2));

    private System() {
    }

    public static native void arraycopy(Object src, int srcPos, Object dst, int dstPos, int length);

    public static native long currentTimeMillis();

    public static native int identityHashCode(Object o);

    public static native void exit(int status);

    public static void gc() {
        Runtime.getRuntime().gc();
    }

    public static String getProperty(String key) {
        return null;
    }

    static native void write(int fd, byte[] b, int off, int len);
}
