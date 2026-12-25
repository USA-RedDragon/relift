package javax.microedition.lcdui;

public abstract class Canvas extends Displayable {
    public static final int UP = 1;
    public static final int FIRE = 8;
    protected Canvas() {}
    protected abstract void paint(Graphics g);
    protected void keyPressed(int keyCode) {}
    public int getGameAction(int keyCode) { return 0; }
    public final void repaint() {}
    public int getWidth() { return 0; }
    public int getHeight() { return 0; }
}
