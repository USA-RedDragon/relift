public class Arith {
    static int fib(int n) {
        return n < 2 ? n : fib(n - 1) + fib(n - 2);
    }

    static int gcd(int a, int b) {
        while (b != 0) {
            int t = a % b;
            a = b;
            b = t;
        }
        return a;
    }

    public static void main(String[] args) {
        int[] xs = {0, 1, -1, 7, -7, 13, 2147483647, -2147483648, 1000000007, -99};
        int[] ys = {1, -1, 3, -3, 2, 16, 31, 33, -2147483648};
        for (int i = 0; i < xs.length; i++) {
            for (int j = 0; j < ys.length; j++) {
                int x = xs[i];
                int y = ys[j];
                System.out.println(x + " " + y + ": " + (x + y) + " " + (x - y) + " " + (x * y) + " "
                    + (x / y) + " " + (x % y) + " " + (x << y) + " " + (x >> y) + " " + (x >>> y) + " "
                    + (x & y) + " " + (x | y) + " " + (x ^ y));
            }
        }
        System.out.println("fib " + fib(20));
        System.out.println("gcd " + gcd(1071, 462));
        byte b = (byte) 200;
        short s = (short) 70000;
        char c = (char) -1;
        System.out.println(b + " " + s + " " + (int) c);
        int k = 5;
        k += 3;
        k *= -2;
        k >>= 1;
        k ^= 0x55;
        System.out.println(k);
        int n = 0;
        for (int i = 0; i < 100; i++) {
            n += i * i;
        }
        System.out.println(n);
        System.out.println(Integer.toHexString(-1) + " " + Integer.toBinaryString(10) + " " + Integer.toOctalString(64));
        System.out.println(Integer.parseInt("-12345") + Integer.parseInt("777"));
        System.out.println(Integer.MAX_VALUE + 1);
        System.out.println(Math.abs(-5) + " " + Math.max(3, 9) + " " + Math.min(-3, 9));
    }
}
