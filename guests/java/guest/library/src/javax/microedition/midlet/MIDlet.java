package javax.microedition.midlet;

public abstract class MIDlet {
    protected MIDlet() {
    }

    protected abstract void startApp() throws MIDletStateChangeException;

    protected abstract void pauseApp();

    protected abstract void destroyApp(boolean unconditional) throws MIDletStateChangeException;

    public final void notifyDestroyed() {
        System.exit(0);
    }

    public final String getAppProperty(String key) {
        if (key == null) {
            throw new NullPointerException();
        }
        return property(key);
    }

    static String property(String key) {
        for (int i = 0;; i += 2) {
            String k = attribute(i);
            if (k == null) {
                return null;
            }
            if (k.equals(key)) {
                return attribute(i + 1);
            }
        }
    }

    private static native String attribute(int i);
}
