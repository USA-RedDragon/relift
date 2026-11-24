package dev.relift.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

/**
 * The game's shader math choice (the runtime's gpu.math setting): exact, the
 * console's own results, or native, this phone's GPU math, which is faster
 * and may change the picture slightly. It lives in the runtime's settings
 * file (SettingsFile), so this page and the runtime's settings screen read
 * and write the same value; each app keeps its own, as it keeps its own GPU
 * driver, and the game reads it when it starts.
 */
final class Maths {
    static final String EXACT = "exact";
    static final String NATIVE = "native";
    /** The setting that holds the choice (runtime/core/settings.c). */
    static final String KEY = "gpu.math";

    final SettingsFile settings;

    Maths(Context ctx) {
        this.settings = SettingsFile.in(ctx.getFilesDir());
        SharedPreferences prefs = ctx.getSharedPreferences("settings", Context.MODE_PRIVATE);
        try {
            settings.adopt(KEY, prefs.getString(KEY, null), EXACT);
            prefs.edit().remove(KEY).commit();
        } catch (java.io.IOException e) {
            Log.w(Drivers.TAG, "the shader math choice could not be moved into " + settings.file + ": " + e);
        }
    }

    /** The choice: EXACT (the default) or NATIVE. */
    String choice() {
        return NATIVE.equals(settings.string(KEY)) ? NATIVE : EXACT;
    }

    /** Sets the choice; EXACT puts the setting back to its default. */
    void setChoice(String mode) {
        try {
            settings.putString(KEY, NATIVE.equals(mode) ? NATIVE : null);
        } catch (java.io.IOException e) {
            Log.w(Drivers.TAG, "the shader math choice could not be saved in " + settings.file + ": " + e);
        }
    }

    /** The name the settings pages show for a mode. */
    static String name(String mode) {
        return NATIVE.equals(mode) ? "Fast" : "Exact";
    }

    /** What a mode means for the player. */
    static String sub(String mode) {
        return NATIVE.equals(mode) ? "Faster on most phones. The picture may differ slightly from the console's"
                : "The same picture as the console";
    }
}
