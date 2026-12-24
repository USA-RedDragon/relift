package fx;

public final class Statics {
    private Statics() {}

    public static final String NAME = "h\u00e9llo w\u00f6rld";
    public static final String CJK = "\u65e5\u672c\u8a9e";
    public static final String ASTRAL = "\uD83D\uDE00 \uD834\uDD1E";
    public static final String WITH_NUL = "a\u0000b";
    public static final String EMPTY = "";
    public static byte B = 7;
    public static short S = -300;
    public static char C = '\u00e9';
    public static int I = 123456;
    public static long L = 0x123456789abcdefL;
    public static float F = 1.5f;
    public static double D = 2.75;
    public static boolean Z = true;
    public static String STR = "static";
    public static Class<?> CLS = String.class;
    public static int[] table;
    public static final StringBuilder BUILDER;

    static {
        table = new int[] {1, 2, 3};
        BUILDER = new StringBuilder();
        BUILDER.append(NAME).append(CJK);
    }

    public static String describe() {
        return NAME + CJK + ASTRAL + WITH_NUL + I + L + F + D;
    }
}
