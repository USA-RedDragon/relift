package dev.relift.app;

import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.FileObserver;
import android.util.Log;
import android.view.Display;
import java.io.File;

final class SecondScreen {
    static final String TOKEN = "dev.relift.app.companion_token";
    private static int nextToken;
    private static SecondScreen owner;

    private final MainActivity main;
    private final Displays displays;
    private final SettingsFile settings;
    private int displayId = -1;
    private int token;
    private SecondScreenActivity activity;
    private FileObserver watch;

    SecondScreen(MainActivity main, Displays displays) {
        this.main = main;
        this.displays = displays;
        settings = SettingsFile.in(main.getFilesDir());
    }

    void startWatching() {
        File directory = settings.file.getParentFile();
        if (directory == null || (!directory.isDirectory() && !directory.mkdirs())) {
            return;
        }
        watch = new FileObserver(directory, FileObserver.CLOSE_WRITE | FileObserver.MOVED_TO | FileObserver.DELETE) {
            @Override
            public void onEvent(int event, String path) {
                if (settings.file.getName().equals(path)) {
                    main.runOnUiThread(() -> {
                        if (watch == this) {
                            main.syncSecondScreen();
                        }
                    });
                }
            }
        };
        watch.startWatching();
    }

    void stopWatching() {
        if (watch != null) {
            watch.stopWatching();
            watch = null;
        }
        finish();
    }

    void sync(boolean visible, boolean resumed) {
        boolean enabled = settings.bool(SecondScreenPolicy.KEY, SecondScreenPolicy.DEFAULT);
        boolean guestPresentation = displays.anyWanted();
        int target = SecondScreenPolicy.target(enabled, visible, guestPresentation,
                enabled && visible && !guestPresentation ? capableDisplay() : -1);
        if (displayId != target) {
            finish();
        }
        if (target < 0 || displayId == target || !resumed) {
            return;
        }
        if (owner != null) {
            owner.finish();
        }
        owner = this;
        displayId = target;
        token = ++nextToken;
        ActivityOptions options = ActivityOptions.makeBasic();
        options.setLaunchDisplayId(target);
        try {
            main.startActivity(intent().putExtra(TOKEN, token), options.toBundle());
        } catch (RuntimeException e) {
            finish();
            Log.w(Drivers.TAG, "Black second screen could not open on display " + target, e);
        }
    }

    private Intent intent() {
        return new Intent(main, SecondScreenActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_MULTIPLE_TASK
                        | Intent.FLAG_ACTIVITY_NO_ANIMATION);
    }

    private int capableDisplay() {
        if (!main.getPackageManager().hasSystemFeature(PackageManager.FEATURE_ACTIVITIES_ON_SECONDARY_DISPLAYS)) {
            return -1;
        }
        ActivityManager manager = main.getSystemService(ActivityManager.class);
        if (manager == null) {
            return -1;
        }
        Intent intent = intent();
        for (Display display : displays.others()) {
            try {
                if (manager.isActivityStartAllowedOnDisplay(main, display.getDisplayId(), intent)) {
                    return display.getDisplayId();
                }
            } catch (RuntimeException e) {
                Log.w(Drivers.TAG, "Black second screen display is unavailable", e);
            }
        }
        return -1;
    }

    static boolean attach(SecondScreenActivity window) {
        Display display = window.getDisplay();
        if (owner == null || window.getIntent().getIntExtra(TOKEN, 0) != owner.token) {
            return false;
        }
        if (display == null || !display.isValid() || display.getDisplayId() != owner.displayId) {
            owner.finish();
            return false;
        }
        owner.activity = window;
        return true;
    }

    static void detached(SecondScreenActivity window) {
        if (owner != null && owner.activity == window) {
            owner.activity = null;
            owner.displayId = -1;
            owner = null;
        }
    }

    void finish() {
        displayId = -1;
        if (owner == this) {
            owner = null;
        }
        if (activity != null) {
            activity.finishAndRemoveTask();
            activity = null;
        }
    }
}
