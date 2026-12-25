package java.lang;

public class Thread implements Runnable {
    public static final int MIN_PRIORITY = 1;
    public static final int NORM_PRIORITY = 5;
    public static final int MAX_PRIORITY = 10;

    private int handle;
    private Runnable target;
    private String name;
    private int priority = NORM_PRIORITY;

    public Thread() {
        this(null, "Thread");
    }

    public Thread(Runnable target) {
        this(target, "Thread");
    }

    public Thread(String name) {
        this(null, name);
    }

    public Thread(Runnable target, String name) {
        this.target = target;
        this.name = name;
    }

    public void run() {
        if (target != null) {
            target.run();
        }
    }

    public native void start();

    public static native Thread currentThread();

    public static native void sleep(long ms) throws InterruptedException;

    public static native void yield();

    public final native boolean isAlive();

    public final native void join() throws InterruptedException;

    public native void interrupt();

    public final String getName() {
        return name;
    }

    public final int getPriority() {
        return priority;
    }

    public final void setPriority(int p) {
        if (p < MIN_PRIORITY || p > MAX_PRIORITY) {
            throw new IllegalArgumentException();
        }
        priority = p;
        setPriority0(p);
    }

    private native void setPriority0(int p);

    public static native int activeCount();

    public String toString() {
        return "Thread[" + name + "," + priority + "]";
    }
}
