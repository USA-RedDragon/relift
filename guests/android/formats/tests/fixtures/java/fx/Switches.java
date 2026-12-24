package fx;

public final class Switches {
    private Switches() {}

    public static int packed(int x) {
        switch (x) {
            case 1: return 10;
            case 2: return 20;
            case 3: return 30;
            case 5: return 50;
            default: return -1;
        }
    }

    public static int sparse(int x) {
        switch (x) {
            case -1000: return 1;
            case 7: return 2;
            case 123456: return 3;
            default: return 0;
        }
    }

    public static int strings(String s) {
        switch (s) {
            case "alpha": return 1;
            case "beta": return 2;
            case "h\u00e9llo": return 3;
            default: return 0;
        }
    }

    public static int fallthrough(int x) {
        int r = 0;
        switch (x) {
            case 0: r += 1;
            case 1: r += 2; break;
            case 2: r += 4;
            default: r += 8;
        }
        return r;
    }
}
