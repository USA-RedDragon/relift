package dev.relift.app;

public final class SecondScreenPolicyTest {
    private static void eq(int actual, int expected) {
        if (actual != expected) {
            throw new AssertionError("expected " + expected + ", got " + actual);
        }
    }

    public static void main(String[] args) {
        eq(SecondScreenPolicy.DEFAULT ? 1 : 0, 0);
        eq(SecondScreenPolicy.target(false, true, false, 2), -1);
        eq(SecondScreenPolicy.target(true, true, true, 2), -1);
        eq(SecondScreenPolicy.target(true, false, false, 2), -1);
        eq(SecondScreenPolicy.target(true, true, false, -1), -1);
        eq(SecondScreenPolicy.target(true, true, false, 2), 2);
        eq(SecondScreenPolicy.refreshMode(1280, 720, new int[] {1, 2, 3, 4},
                new int[] {1280, 1920, 1280, 1280}, new int[] {720, 1080, 720, 720},
                new float[] {120, 60, 59.94f, 60}), 4);
        eq(SecondScreenPolicy.refreshMode(1920, 1080, new int[] {1, 2},
                new int[] {1280, 1920}, new int[] {720, 1080}, new float[] {60, 120}), 0);
    }
}
