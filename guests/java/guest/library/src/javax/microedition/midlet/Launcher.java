package javax.microedition.midlet;

final class Launcher {
    private Launcher() {
    }

    public static void main(String[] args) throws Exception {
        MIDlet m = (MIDlet) Class.forName(args[0]).newInstance();
        try {
            m.startApp();
        } catch (MIDletStateChangeException e) {
            m.destroyApp(true);
            System.exit(0);
        }
    }
}
