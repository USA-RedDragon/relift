package fx.midlet;

import javax.microedition.lcdui.Canvas;
import javax.microedition.lcdui.Graphics;

class Board extends Canvas implements Runnable {
    private int x;
    private int score;
    private final int[] cells = new int[16];

    protected void paint(Graphics g) {
        g.setColor(0x000000);
        g.fillRect(0, 0, getWidth(), getHeight());
        g.setColor(0xffffff);
        for (int i = 0; i < cells.length; i++) {
            if (cells[i] != 0) {
                g.fillRect((i & 3) * 8 + x, (i >> 2) * 8, 7, 7);
            }
        }
        g.drawString("Score " + score, 0, 0, 20);
    }

    protected void keyPressed(int keyCode) {
        switch (getGameAction(keyCode)) {
            case UP:
                x--;
                break;
            case FIRE:
                cells[score & 15] ^= 1;
                score++;
                break;
            default:
                break;
        }
        repaint();
    }

    public void run() {
        synchronized (this) {
            x = 0;
        }
    }
}
