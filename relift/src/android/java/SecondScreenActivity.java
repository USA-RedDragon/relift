package dev.relift.app;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.hardware.display.DisplayManager;
import android.os.Bundle;
import android.view.Display;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

public final class SecondScreenActivity extends Activity implements DisplayManager.DisplayListener {
    private DisplayManager displays;
    private int displayId;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (!SecondScreen.attach(this)) {
            finishAndRemoveTask();
            return;
        }
        displayId = getDisplay().getDisplayId();
        getWindow().setBackgroundDrawable(new ColorDrawable(Color.BLACK));
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE | WindowManager.LayoutParams.FLAG_FULLSCREEN);
        View empty = new View(this);
        empty.setBackgroundColor(Color.BLACK);
        setContentView(empty);
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars != null) {
            bars.hide(WindowInsets.Type.systemBars());
        }
        displays = getSystemService(DisplayManager.class);
        displays.registerDisplayListener(this, null);
        onDisplayChanged(displayId);
    }

    @Override
    public void onDisplayAdded(int id) {
    }

    @Override
    public void onDisplayRemoved(int id) {
        if (id == displayId) {
            finishAndRemoveTask();
        }
    }

    @Override
    public void onDisplayChanged(int id) {
        if (id != displayId || isFinishing()) {
            return;
        }
        Display display = displays.getDisplay(id);
        if (display == null || !display.isValid()) {
            finishAndRemoveTask();
            return;
        }
        Display.Mode current = display.getMode();
        Display.Mode[] modes = display.getSupportedModes();
        int[] ids = new int[modes.length];
        int[] widths = new int[modes.length];
        int[] heights = new int[modes.length];
        float[] rates = new float[modes.length];
        for (int i = 0; i < modes.length; i++) {
            ids[i] = modes[i].getModeId();
            widths[i] = modes[i].getPhysicalWidth();
            heights[i] = modes[i].getPhysicalHeight();
            rates[i] = modes[i].getRefreshRate();
        }
        int preferred = SecondScreenPolicy.refreshMode(current.getPhysicalWidth(), current.getPhysicalHeight(),
                ids, widths, heights, rates);
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        if (attributes.preferredDisplayModeId != preferred) {
            attributes.preferredDisplayModeId = preferred;
            getWindow().setAttributes(attributes);
        }
    }

    @Override
    protected void onDestroy() {
        if (displays != null) {
            displays.unregisterDisplayListener(this);
        }
        SecondScreen.detached(this);
        super.onDestroy();
    }
}
