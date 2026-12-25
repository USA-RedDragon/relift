public class Switches {
    static String dense(int k) {
        switch (k) {
            case 0:
                return "zero";
            case 1:
                return "one";
            case 2:
            case 3:
                return "two-three";
            case 4:
                return "four";
            case 6:
                return "six";
            default:
                return "other";
        }
    }

    static int sparse(int k) {
        int r = 0;
        switch (k) {
            case -1000:
                r = 1;
                break;
            case 7:
                r = 2;
            case 100:
                r += 3;
                break;
            case 65536:
                r = 4;
                break;
            case 2147483647:
                r = 5;
                break;
            default:
                r = -1;
        }
        return r;
    }

    static int chars(char c) {
        switch (c) {
            case 'a':
                return 1;
            case 'e':
                return 2;
            case 'z':
                return 3;
            default:
                return 0;
        }
    }

    public static void main(String[] args) {
        for (int k = -2; k <= 8; k++) {
            System.out.print(dense(k) + " ");
        }
        System.out.println();
        int[] ks = {-1000, 7, 100, 65536, 2147483647, 0, -1};
        for (int i = 0; i < ks.length; i++) {
            System.out.print(sparse(ks[i]) + " ");
        }
        System.out.println();
        String w = "amazed";
        int s = 0;
        for (int i = 0; i < w.length(); i++) {
            s = s * 4 + chars(w.charAt(i));
        }
        System.out.println(s);
    }
}
