package dev.relift.launcher;

import android.app.NativeActivity;
import android.content.Intent;
import android.net.Uri;
import android.view.KeyEvent;
import android.view.MotionEvent;

public final class Launcher extends NativeActivity {
    // HttpsURLConnection uses the device trust store. The Rust queue owns the
    // stream, pause/resume, size limit, hashing and atomic commit.
    public java.io.InputStream openDownload(String url, long offset, boolean releasePage) throws java.io.IOException {
        javax.net.ssl.HttpsURLConnection connection =
            (javax.net.ssl.HttpsURLConnection) new java.net.URL(url).openConnection();
        connection.setRequestProperty("User-Agent", "relift-launcher");
        connection.setRequestProperty("Accept-Encoding", "identity");
        connection.setConnectTimeout(15000);
        connection.setReadTimeout(25000);
        if (offset > 0) connection.setRequestProperty("Range", "bytes=" + offset + "-");
        if (releasePage) {
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("Accept", "application/vnd.github+json");
        }
        int status = connection.getResponseCode();
        if (releasePage) {
            // Give the shared Rust page parser the same rate-limit signals as curl.
            StringBuilder headers = new StringBuilder("HTTP/1.1 ").append(status).append("\r\n");
            for (String field : new String[]{"X-RateLimit-Remaining", "X-RateLimit-Reset", "Retry-After"}) {
                String value = connection.getHeaderField(field);
                if (value != null) headers.append(field).append(": ").append(value).append("\r\n");
            }
            java.io.InputStream head = new java.io.ByteArrayInputStream(
                headers.append("\r\n").toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
            if (status == java.net.HttpURLConnection.HTTP_OK)
                return new java.io.SequenceInputStream(head, connection.getInputStream());
            connection.disconnect();
            return head;
        }
        if (offset == 0 ? status != java.net.HttpURLConnection.HTTP_OK :
                status != java.net.HttpURLConnection.HTTP_PARTIAL ||
                !String.valueOf(connection.getHeaderField("Content-Range")).startsWith("bytes " + offset + "-")) {
            connection.disconnect();
            throw new java.io.IOException("Invalid download response: " + status);
        }
        return connection.getInputStream();
    }

    private final java.util.concurrent.ArrayBlockingQueue<Integer> buttons =
        new java.util.concurrent.ArrayBlockingQueue<>(32);
    private int held;
    private long repeatAt;
    public synchronized int takeButton() {
        Integer next = buttons.poll();
        if (next != null) return next;
        long now = android.os.SystemClock.uptimeMillis();
        if (held == 0 || now < repeatAt) return 0;
        repeatAt = now + 125;
        return held;
    }
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int key = event.getKeyCode();
        switch (key) {
        case KeyEvent.KEYCODE_DPAD_UP: case KeyEvent.KEYCODE_DPAD_DOWN:
        case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_DPAD_RIGHT:
        case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_BUTTON_B:
        case KeyEvent.KEYCODE_BUTTON_X: case KeyEvent.KEYCODE_BUTTON_Y:
        case KeyEvent.KEYCODE_BUTTON_L1: case KeyEvent.KEYCODE_BUTTON_R1:
        case KeyEvent.KEYCODE_BUTTON_START: case KeyEvent.KEYCODE_BACK:
            if (event.getAction() == KeyEvent.ACTION_DOWN &&
                (event.getRepeatCount() == 0 || (key >= 19 && key <= 22))) buttons.offer(key);
            return true;
        default: return super.dispatchKeyEvent(event);
        }
    }
    @Override public synchronized boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (!event.isFromSource(android.view.InputDevice.SOURCE_JOYSTICK))
            return super.dispatchGenericMotionEvent(event);
        float x = event.getAxisValue(MotionEvent.AXIS_HAT_X) + event.getAxisValue(MotionEvent.AXIS_X);
        float y = event.getAxisValue(MotionEvent.AXIS_HAT_Y) + event.getAxisValue(MotionEvent.AXIS_Y);
        int direction = Math.max(Math.abs(x), Math.abs(y)) < 0.6f ? 0 :
            Math.abs(x) > Math.abs(y) ? (x < 0 ? KeyEvent.KEYCODE_DPAD_LEFT : KeyEvent.KEYCODE_DPAD_RIGHT) :
            (y < 0 ? KeyEvent.KEYCODE_DPAD_UP : KeyEvent.KEYCODE_DPAD_DOWN);
        if (held != direction) {
            held = direction;
            repeatAt = android.os.SystemClock.uptimeMillis() + 385;
            if (held != 0) buttons.offer(held);
        }
        return true;
    }
    @Override protected void onPause() {
        synchronized (this) { held = 0; buttons.clear(); }
        super.onPause();
    }

    public void installUpdate() throws android.content.pm.PackageManager.NameNotFoundException {
        android.content.pm.PackageManager pm = getPackageManager();
        int flags = android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES;
        android.content.pm.PackageInfo installed = pm.getPackageInfo(getPackageName(), flags);
        android.content.pm.PackageInfo candidate = pm.getPackageArchiveInfo(
            new java.io.File(getFilesDir(), "update.apk").getAbsolutePath(), flags);
        if (candidate == null || !getPackageName().equals(candidate.packageName) ||
            candidate.getLongVersionCode() <= installed.getLongVersionCode() ||
            candidate.signingInfo == null || installed.signingInfo == null ||
            !java.util.Arrays.equals(candidate.signingInfo.getApkContentsSigners(),
                                     installed.signingInfo.getApkContentsSigners())) {
            throw new SecurityException("Not a newer, matching launcher package");
        }
        Uri apk = Uri.parse("content://" + getPackageName() + ".update/update.apk");
        Intent open = new Intent(Intent.ACTION_INSTALL_PACKAGE)
            .setDataAndType(apk, "application/vnd.android.package-archive")
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        // Never offer the private APK to a general-purpose file viewer.
        android.content.pm.ResolveInfo installer = pm.resolveActivity(open,
            android.content.pm.PackageManager.MATCH_SYSTEM_ONLY |
            android.content.pm.PackageManager.MATCH_DEFAULT_ONLY);
        if (installer == null || installer.activityInfo == null) {
            throw new IllegalStateException("System installer unavailable");
        }
        open.setClassName(installer.activityInfo.packageName, installer.activityInfo.name);
        startActivity(open);
    }
}