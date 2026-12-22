package dev.relift.app;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * The runtime's per-user settings file (runtime/core/settings.c, rl_settings_user_file): a flat JSON object of
 * setting keys to values, which the game reads at start. The app's pages read and write their choices here, so
 * every setting lives in the runtime's registry and nowhere else. On Android the runtime's HOME is the app's files
 * folder and its app name is "relift", so the file is files/.local/share/relift/settings.json, one per game (each
 * game is its own app). Writes keep every other entry as written and go through a temporary file and a rename, as
 * rl_settings_save does. Plain Java (no android.*), so its tests run on the host.
 */
final class SettingsFile {
    /** One entry: the key and the value's JSON text as written. */
    private static final class Entry {
        final String key;
        String raw;

        Entry(String key, String raw) {
            this.key = key;
            this.raw = raw;
        }
    }

    final File file;

    SettingsFile(File file) {
        this.file = file;
    }

    /** The settings file of the runtime whose HOME is filesDir. */
    static SettingsFile in(File filesDir) {
        return new SettingsFile(new File(filesDir, ".local/share/relift/settings.json"));
    }

    /** The string value of key, or null when the file has none, is not a settings file or holds another type. */
    synchronized String string(String key) {
        try {
            for (Entry e : read()) {
                if (e.key.equals(key)) {
                    return e.raw.startsWith("\"") ? new Parser(e.raw).string() : null;
                }
            }
        } catch (IOException e) {
            return null;
        }
        return null;
    }

    synchronized boolean bool(String key, boolean fallback) {
        try {
            for (Entry entry : read()) {
                if (entry.key.equals(key)) {
                    return "true".equals(entry.raw) || (!"false".equals(entry.raw) && fallback);
                }
            }
        } catch (IOException e) {
            return fallback;
        }
        return fallback;
    }

    /** Writes key as a string, or removes it (back to its default) when value is null. */
    synchronized void putString(String key, String value) throws IOException {
        List<Entry> all = file.exists() ? read() : new ArrayList<>();
        Entry at = null;
        for (Entry e : all) {
            if (e.key.equals(key)) {
                at = e;
            }
        }
        if (value == null) {
            if (at == null) {
                return;
            }
            all.remove(at);
        } else if (at == null) {
            all.add(new Entry(key, quote(value)));
        } else {
            at.raw = quote(value);
        }
        write(all);
    }

    /**
     * Moves a value an older app version kept elsewhere (old, or null for none) into key, unless the file already
     * has key; a value equal to the setting's default leaves the file as it is.
     */
    synchronized void adopt(String key, String old, String def) throws IOException {
        if (old == null || old.equals(def) || hasKey(key)) {
            return;
        }
        putString(key, old);
    }

    private boolean hasKey(String key) throws IOException {
        for (Entry e : read()) {
            if (e.key.equals(key)) {
                return true;
            }
        }
        return false;
    }

    private List<Entry> read() throws IOException {
        if (!file.exists()) {
            return new ArrayList<>();
        }
        return new Parser(new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8)).object();
    }

    private void write(List<Entry> all) throws IOException {
        StringBuilder b = new StringBuilder("{");
        boolean first = true;
        for (Entry e : all) {
            b.append(first ? "\n  " : ",\n  ").append(quote(e.key)).append(": ").append(e.raw);
            first = false;
        }
        b.append(first ? "}\n" : "\n}\n");
        File dir = file.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("cannot make " + dir);
        }
        File tmp = new File(file.getPath() + ".tmp");
        try (OutputStream out = new FileOutputStream(tmp)) {
            out.write(b.toString().getBytes(StandardCharsets.UTF_8));
            out.flush();
        }
        if (!tmp.renameTo(file)) {
            tmp.delete();
            throw new IOException("cannot write " + file);
        }
    }

    static String quote(String s) {
        StringBuilder b = new StringBuilder("\"");
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '"' || c == '\\') {
                b.append('\\').append(c);
            } else if (c < 0x20) {
                b.append(String.format("\\u%04x", (int) c));
            } else {
                b.append(c);
            }
        }
        return b.append('"').toString();
    }

    /** A reader of the flat object the runtime writes: keys to strings, numbers, booleans or null. */
    private static final class Parser {
        final String t;
        int p;

        Parser(String t) {
            this.t = t;
        }

        IOException bad() {
            return new IOException("not a JSON object of settings at " + p);
        }

        void ws() {
            while (p < t.length() && Character.isWhitespace(t.charAt(p))) {
                p++;
            }
        }

        List<Entry> object() throws IOException {
            List<Entry> out = new ArrayList<>();
            ws();
            if (p >= t.length() || t.charAt(p++) != '{') {
                throw bad();
            }
            ws();
            if (p < t.length() && t.charAt(p) == '}') {
                p++;
            } else {
                while (true) {
                    ws();
                    String key = string();
                    ws();
                    if (p >= t.length() || t.charAt(p++) != ':') {
                        throw bad();
                    }
                    ws();
                    int start = p;
                    if (p < t.length() && t.charAt(p) == '"') {
                        string();
                    } else {
                        while (p < t.length() && ",}".indexOf(t.charAt(p)) < 0 && !Character.isWhitespace(t.charAt(p))) {
                            p++;
                        }
                        if (p == start || "{[".indexOf(t.charAt(start)) >= 0) {
                            throw bad();
                        }
                    }
                    out.add(new Entry(key, t.substring(start, p)));
                    ws();
                    if (p < t.length() && t.charAt(p) == ',') {
                        p++;
                        continue;
                    }
                    if (p >= t.length() || t.charAt(p++) != '}') {
                        throw bad();
                    }
                    break;
                }
            }
            ws();
            if (p != t.length()) {
                throw bad();
            }
            return out;
        }

        String string() throws IOException {
            if (p >= t.length() || t.charAt(p++) != '"') {
                throw bad();
            }
            StringBuilder b = new StringBuilder();
            while (p < t.length()) {
                char c = t.charAt(p++);
                if (c == '"') {
                    return b.toString();
                }
                if (c != '\\') {
                    b.append(c);
                    continue;
                }
                if (p >= t.length()) {
                    break;
                }
                char e = t.charAt(p++);
                switch (e) {
                    case 'n': b.append('\n'); break;
                    case 't': b.append('\t'); break;
                    case 'r': b.append('\r'); break;
                    case 'b': b.append('\b'); break;
                    case 'f': b.append('\f'); break;
                    case 'u':
                        if (p + 4 > t.length()) {
                            throw bad();
                        }
                        try {
                            b.append((char) Integer.parseInt(t.substring(p, p + 4), 16));
                        } catch (NumberFormatException x) {
                            throw bad();
                        }
                        p += 4;
                        break;
                    default: b.append(e); break;
                }
            }
            throw bad();
        }
    }
}
