public class Casts {
    interface I {
    }

    interface J extends I {
    }

    static class P implements J {
    }

    static class Q extends P {
    }

    static class R {
    }

    static String check(Object o) {
        return (o instanceof I ? "I" : "-") + (o instanceof J ? "J" : "-") + (o instanceof P ? "P" : "-")
            + (o instanceof Q ? "Q" : "-") + (o instanceof R ? "R" : "-") + (o instanceof Object ? "O" : "-")
            + (o instanceof Object[] ? "A" : "-") + (o instanceof I[] ? "Ai" : "-");
    }

    static String cast(Object o) {
        try {
            P p = (P) o;
            return "P ok " + (p == null);
        } catch (ClassCastException e) {
            return "CCE " + e.getClass().getName();
        }
    }

    public static void main(String[] args) {
        Object[] os = {new P(), new Q(), new R(), null, "str", new Q[1], new P[0][0], new int[1]};
        for (int i = 0; i < os.length; i++) {
            System.out.println(i + " " + check(os[i]) + " " + cast(os[i]));
        }
        I[] is = new Q[2];
        is[0] = new Q();
        try {
            is[1] = new P();
            System.out.println("stored");
        } catch (ArrayStoreException e) {
            System.out.println("ASE");
        }
        long l = (long) Integer.MAX_VALUE * 3;
        int t = (int) l;
        short sh = (short) t;
        char ch = (char) sh;
        byte by = (byte) ch;
        System.out.println(l + " " + t + " " + sh + " " + (int) ch + " " + by + " " + (float) l + " " + (double) t);
    }
}
