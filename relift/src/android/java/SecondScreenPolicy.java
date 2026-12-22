package dev.relift.app;

final class SecondScreenPolicy {
    static final String KEY = "display.second_screen_black";
    static final boolean DEFAULT = false;

    private SecondScreenPolicy() {
    }

    static int target(boolean enabled, boolean visible, boolean guestPresentation, int capableDisplay) {
        return enabled && visible && !guestPresentation ? capableDisplay : -1;
    }

    static int refreshMode(int width, int height, int[] ids, int[] widths, int[] heights, float[] rates) {
        int selected = 0;
        float best = 1f;
        for (int i = 0; i < ids.length; i++) {
            float distance = Math.abs(rates[i] - 60f);
            if (widths[i] == width && heights[i] == height && distance < best) {
                selected = ids[i];
                best = distance;
            }
        }
        return selected;
    }
}
