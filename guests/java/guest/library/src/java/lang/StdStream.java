package java.lang;

import java.io.OutputStream;

final class StdStream extends OutputStream {
    private final int fd;

    StdStream(int fd) {
        this.fd = fd;
    }

    public void write(int b) {
        byte[] a = new byte[1];
        a[0] = (byte) b;
        System.write(fd, a, 0, 1);
    }

    public void write(byte[] b, int off, int len) {
        if (off < 0 || len < 0 || off > b.length - len) {
            throw new IndexOutOfBoundsException();
        }
        System.write(fd, b, off, len);
    }
}
