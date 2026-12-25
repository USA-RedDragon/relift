public class Exceptions {
    static class MyException extends Exception {
        int code;

        MyException(String m, int code) {
            super(m);
            this.code = code;
        }
    }

    static class Other extends RuntimeException {
        Other(String m) {
            super(m);
        }
    }

    static StringBuffer trail = new StringBuffer();

    static void thrower(int k) throws MyException {
        trail.append("t").append(k);
        if (k == 1) {
            throw new MyException("one", 1);
        }
        if (k == 2) {
            throw new Other("two");
        }
        if (k == 3) {
            int[] a = new int[2];
            a[k] = 1;
        }
        if (k == 4) {
            Object o = null;
            o.hashCode();
        }
        if (k == 5) {
            int z = k - 5;
            trail.append(10 / z);
        }
        if (k == 6) {
            Object o = "s";
            Integer i = (Integer) o;
            trail.append(i);
        }
        if (k == 7) {
            int[] a = new int[k - 10];
            trail.append(a.length);
        }
        if (k == 8) {
            Object[] a = new String[1];
            a[0] = new Integer(1);
        }
        if (k == 9) {
            long z = k - 9;
            trail.append(5L % z);
        }
        trail.append("ok");
    }

    static int withFinally(int k) {
        try {
            if (k > 0) {
                return k * 10;
            }
            thrower(k + 3);
            return -1;
        } catch (MyException e) {
            return -2;
        } catch (RuntimeException e) {
            trail.append("[rt ").append(e.getClass().getName()).append(']');
            return -3;
        } finally {
            trail.append("{finally ").append(k).append('}');
        }
    }

    static String nested(int k) {
        try {
            try {
                thrower(k);
            } catch (Other e) {
                trail.append("inner ").append(e.getMessage()).append(';');
                throw new MyException("rethrown " + e.getMessage(), 9);
            } finally {
                trail.append("innerfinally;");
            }
        } catch (MyException e) {
            return "outer " + e.getMessage() + " " + e.code;
        }
        return "none";
    }

    static int depth(int n) {
        if (n == 0) {
            throw new Other("deep");
        }
        return depth(n - 1) + 1;
    }

    public static void main(String[] args) {
        for (int k = 0; k <= 9; k++) {
            trail.setLength(0);
            String r;
            try {
                thrower(k);
                r = "none";
            } catch (MyException e) {
                r = "My " + e.getMessage() + " " + e.code;
            } catch (ArithmeticException e) {
                r = "Arith " + e.getMessage();
            } catch (RuntimeException e) {
                r = "RT " + e.getClass().getName();
            }
            System.out.println(k + ": " + r + " | " + trail);
        }
        for (int k = -3; k <= 2; k++) {
            trail.setLength(0);
            int v = withFinally(k);
            System.out.println("finally " + k + " -> " + v + " | " + trail);
        }
        for (int k = 0; k <= 2; k++) {
            trail.setLength(0);
            System.out.println("nested " + k + " -> " + nested(k) + " | " + trail);
        }
        try {
            depth(50);
        } catch (Other e) {
            System.out.println("caught " + e.getMessage() + " " + (e instanceof RuntimeException));
        }
        Throwable t = new Throwable("plain");
        System.out.println(t.getMessage() + " " + new Exception().getMessage() + " " + new Other("x").toString());
        try {
            throw new Error("an error");
        } catch (Throwable e) {
            System.out.println("Throwable " + e.toString());
        }
        int count = 0;
        for (int i = 0; i < 1000; i++) {
            try {
                if (i % 3 == 0) {
                    throw new Other("loop");
                }
                count++;
            } catch (Other e) {
                count += 2;
            }
        }
        System.out.println("count " + count);
    }
}
