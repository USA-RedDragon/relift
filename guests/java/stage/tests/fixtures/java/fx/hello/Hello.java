package fx.hello;

import javax.microedition.midlet.MIDlet;
import javax.microedition.midlet.MIDletStateChangeException;

public class Hello extends MIDlet implements Runnable {
    private int started;

    public Hello() {
        System.out.println("constructed " + getClass().getName());
    }

    public void run() {
        System.out.println("worker ran after start " + started);
    }

    protected void startApp() throws MIDletStateChangeException {
        started++;
        System.out.println("startApp " + started);
        System.out.println("name " + getAppProperty("MIDlet-Name"));
        System.out.println("greeting " + getAppProperty("Fixture-Greeting"));
        System.out.println("missing " + getAppProperty("Fixture-Missing"));
        Thread t = new Thread(this);
        t.start();
        try {
            t.join();
        } catch (InterruptedException e) {
            System.out.println("interrupted");
        }
        System.out.println("destroying");
        notifyDestroyed();
        System.out.println("after notifyDestroyed");
    }

    protected void pauseApp() {
        System.out.println("pauseApp");
    }

    protected void destroyApp(boolean unconditional) {
        System.out.println("destroyApp " + unconditional);
    }
}
