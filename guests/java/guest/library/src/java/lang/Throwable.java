package java.lang;

public class Throwable {
    private String detailMessage;

    public Throwable() {
    }

    public Throwable(String message) {
        detailMessage = message;
    }

    public String getMessage() {
        return detailMessage;
    }

    public String toString() {
        String m = getMessage();
        String n = getClass().getName();
        return m != null ? n + ": " + m : n;
    }

    public void printStackTrace() {
        System.err.println(this);
    }
}
