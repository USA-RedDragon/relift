package fx.midlet;

import javax.microedition.lcdui.Display;
import javax.microedition.midlet.MIDlet;

public class Game extends MIDlet {
    private Board board;

    protected void startApp() {
        if (board == null) {
            board = new Board();
        }
        Display.getDisplay(this).setCurrent(board);
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {}
}
