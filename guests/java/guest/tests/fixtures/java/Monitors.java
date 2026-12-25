public class Monitors {
    static class Box {
        int value;

        synchronized void add(int k) {
            value += k;
        }

        synchronized int addTwice(int k) {
            add(k);
            add(k);
            return value;
        }

        synchronized String inside() {
            return held(this);
        }

        static synchronized String insideStatic() {
            return held(Box.class);
        }

        synchronized void fail(int k) {
            value += k;
            throw new IllegalStateException("fail " + k);
        }
    }

    static int statics;

    static synchronized void bump() {
        statics++;
    }

    static synchronized int bumpNested(int depth) {
        statics++;
        if (depth > 0) {
            return bumpNested(depth - 1);
        }
        return statics;
    }

    static String held(Object o) {
        try {
            o.notify();
            return "held";
        } catch (IllegalMonitorStateException e) {
            return "free";
        }
    }

    static int earlyReturn(Object o, int k) {
        synchronized (o) {
            if (k > 2) {
                return k * 10;
            }
        }
        return k;
    }

    static int loopExits(Object o) {
        int n = 0;
        for (int i = 0; i < 10; i++) {
            synchronized (o) {
                if (i == 2) {
                    continue;
                }
                if (i == 6) {
                    break;
                }
                n += i;
            }
        }
        return n;
    }

    static void throwsInside(Object o, int k) {
        synchronized (o) {
            if (k == 1) {
                throw new RuntimeException("inside");
            }
            if (k == 2) {
                int[] a = new int[1];
                a[k] = 1;
            }
            if (k == 3) {
                Object x = null;
                x.hashCode();
            }
        }
    }

    static int lockOther(final Object o) throws InterruptedException {
        final int[] got = new int[1];
        Thread t = new Thread() {
            public void run() {
                synchronized (o) {
                    got[0] = 42;
                }
            }
        };
        t.start();
        t.join();
        return got[0];
    }

    public static void main(String[] args) throws Exception {
        Box b = new Box();
        b.add(3);
        System.out.println("add " + b.value);
        System.out.println("inside " + b.inside() + " after " + held(b));
        System.out.println("insideStatic " + Box.insideStatic() + " after " + held(Box.class));
        System.out.println("addTwice " + b.addTwice(5));
        try {
            b.fail(7);
        } catch (IllegalStateException e) {
            System.out.println("caught " + e.getMessage() + " value " + b.value + " " + held(b));
        }
        System.out.println("other thread after fail " + lockOther(b));

        bump();
        bump();
        System.out.println("statics " + statics + " nested " + bumpNested(4));

        Object o = new Object();
        synchronized (o) {
            synchronized (o) {
                synchronized (o) {
                    System.out.println("depth 3 " + held(o));
                }
                System.out.println("depth 2 " + held(o));
            }
            System.out.println("depth 1 " + held(o));
        }
        System.out.println("depth 0 " + held(o));

        Object p = new Object();
        synchronized (o) {
            synchronized (p) {
                System.out.println("two " + held(o) + " " + held(p));
            }
            System.out.println("one " + held(o) + " " + held(p));
        }

        System.out.println("earlyReturn " + earlyReturn(o, 1) + " " + earlyReturn(o, 5) + " " + held(o));
        System.out.println("loopExits " + loopExits(o) + " " + held(o));
        for (int k = 0; k < 4; k++) {
            try {
                throwsInside(o, k);
                System.out.println("throwsInside " + k + " none " + held(o));
            } catch (RuntimeException e) {
                String n = e.getClass().getName();
                System.out.println("throwsInside " + k + " " + n.substring(n.lastIndexOf('.') + 1) + " " + held(o));
            }
        }
        System.out.println("other thread after exits " + lockOther(o));

        try {
            o.notifyAll();
            System.out.println("notifyAll no IMSE");
        } catch (IllegalMonitorStateException e) {
            System.out.println("notifyAll IMSE");
        }
        try {
            o.wait();
            System.out.println("wait no IMSE");
        } catch (IllegalMonitorStateException e) {
            System.out.println("wait IMSE");
        }
        try {
            o.wait(5);
            System.out.println("timed wait no IMSE");
        } catch (IllegalMonitorStateException e) {
            System.out.println("timed wait IMSE");
        }
        synchronized (o) {
            o.wait(5);
            o.wait(1, 0);
            System.out.println("timed waits returned " + held(o));
        }
        try {
            synchronized (o) {
                o.wait(-1);
            }
            System.out.println("negative wait no exception");
        } catch (IllegalArgumentException e) {
            System.out.println("negative wait IllegalArgumentException " + held(o));
        }
        Object n = null;
        try {
            synchronized (n) {
                System.out.println("locked null");
            }
        } catch (NullPointerException e) {
            System.out.println("lock null NullPointerException");
        }
    }
}
