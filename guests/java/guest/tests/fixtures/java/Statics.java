public class Statics {
    static StringBuffer log = new StringBuffer();

    static class A {
        static int a = init("A.a", 1);

        static {
            init("A.static", 0);
        }

        static void touch() {
            init("A.touch", 0);
        }
    }

    static class B extends A {
        static int b = init("B.b", A.a + 1);
        static final int CONST = 99;
        static final String NAME = "constant";
    }

    static class C {
        static int c;

        static {
            c = B.b * 10;
            init("C.static", c);
        }
    }

    static int init(String what, int v) {
        log.append(what).append('=').append(v).append(' ');
        return v;
    }

    static int counter;

    static int next() {
        return ++counter;
    }

    public static void main(String[] args) {
        System.out.println("start " + log);
        System.out.println(B.CONST + " " + B.NAME);
        System.out.println("after const " + log);
        A.touch();
        System.out.println("after touch " + log);
        System.out.println(B.b);
        System.out.println("after B " + log);
        System.out.println(C.c);
        System.out.println("after C " + log);
        for (int i = 0; i < 3; i++) {
            next();
        }
        System.out.println(counter + " " + next());
        long[] cache = new long[2];
        cache[0] = Long.MAX_VALUE;
        System.out.println(cache[0] + " " + Integer.MIN_VALUE + " " + Math.PI);
    }
}
