package dev.relift.app;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * Tests of the runtime's settings file as the app reads and writes it (SettingsFile), run on the host with plain
 * javac and java by scripts/ci/lint.sh: the path the runtime reads on Android, other entries kept as written,
 * removing a key, moving an older choice in once, and a file that is not a settings file.
 */
public final class SettingsFileTest {
    private static int failed;
    private static int passed;
    private static File scratch;

    interface Case {
        void run() throws Exception;
    }

    public static void main(String[] args) throws Exception {
        scratch = new File(System.getProperty("java.io.tmpdir"), "relift-settingsfile-test-" + ProcessHandle.current().pid());
        rm(scratch);
        scratch.mkdirs();
        try {
            run("is the file the runtime reads with HOME at the files folder", SettingsFileTest::path);
            run("keeps the other entries as written", SettingsFileTest::keepsOthers);
            run("a null value removes the key", SettingsFileTest::removes);
            run("moves an older choice in once", SettingsFileTest::adopts);
            run("reads escapes and refuses a file that is not a settings object", SettingsFileTest::malformed);
            run("reads only native JSON booleans for the companion", SettingsFileTest::companion);
        } finally {
            rm(scratch);
        }
        System.out.println(passed + " passed, " + failed + " failed");
        if (failed > 0) {
            System.exit(1);
        }
    }

    static void run(String name, Case c) {
        try {
            c.run();
            passed++;
            System.out.println("ok   " + name);
        } catch (Throwable t) {
            failed++;
            System.out.println("FAIL " + name + ": " + t);
        }
    }

    static void check(boolean ok, String what) {
        if (!ok) {
            throw new AssertionError(what);
        }
    }

    static String text(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    }

    static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    static void rm(File f) {
        File[] in = f.listFiles();
        if (in != null) {
            for (File c : in) {
                rm(c);
            }
        }
        f.delete();
    }

    static void companion() throws Exception {
        SettingsFile s = SettingsFile.in(new File(scratch, "companion"));
        String key = "display.second_screen_black";
        check(!s.bool(key, false), "missing setting defaults to off");
        write(s.file, "{\"" + key + "\":true}");
        check(s.bool(key, false), "persisted opt-in is honored");
        write(s.file, "{\"" + key + "\":false}");
        check(!s.bool(key, true), "persisted opt-out is honored");
        write(s.file, "{\"" + key + "\":\"true\"}");
        check(!s.bool(key, false), "a string does not opt in");
    }

    static void path() {
        File files = new File(scratch, "files");
        check(SettingsFile.in(files).file.equals(new File(files, ".local/share/relift/settings.json")),
                "rl_settings_user_file with HOME=files and app relift");
    }

    static void keepsOthers() throws Exception {
        SettingsFile s = SettingsFile.in(new File(scratch, "keep"));
        write(s.file, "{\n  \"input.touch_pad.opacity\": 60,\n  \"video.fullscreen\": true,\n  \"gpu.math\": \"native\"\n}\n");
        check(s.string("video.gpu_driver") == null, "no choice yet");
        s.putString("video.gpu_driver", "turnip-26");
        check("turnip-26".equals(s.string("video.gpu_driver")), "read back");
        check(text(s.file).equals("{\n  \"input.touch_pad.opacity\": 60,\n  \"video.fullscreen\": true,\n"
                + "  \"gpu.math\": \"native\",\n  \"video.gpu_driver\": \"turnip-26\"\n}\n"), text(s.file));
        s.putString("video.gpu_driver", "turnip-25");
        check(text(s.file).contains("\"video.gpu_driver\": \"turnip-25\"\n}"), text(s.file));
        check(s.string("input.touch_pad.opacity") == null, "a number is not a string");
        check(!new File(s.file.getPath() + ".tmp").exists(), "no temporary file left");
    }

    static void removes() throws Exception {
        SettingsFile s = SettingsFile.in(new File(scratch, "remove"));
        s.putString("video.gpu_driver", null);
        check(!s.file.exists(), "removing from no file writes none");
        s.putString("video.gpu_driver", "a");
        s.putString("gpu.math", "native");
        s.putString("video.gpu_driver", null);
        check(text(s.file).equals("{\n  \"gpu.math\": \"native\"\n}\n"), text(s.file));
        s.putString("gpu.math", null);
        check(text(s.file).equals("{}\n"), text(s.file));
    }

    static void adopts() throws Exception {
        SettingsFile s = SettingsFile.in(new File(scratch, "adopt"));
        s.adopt("video.gpu_driver", "system", "system");
        check(!s.file.exists(), "the default is not written");
        s.adopt("video.gpu_driver", "turnip-26", "system");
        check("turnip-26".equals(s.string("video.gpu_driver")), "moved in");
        s.adopt("video.gpu_driver", "older", "system");
        check("turnip-26".equals(s.string("video.gpu_driver")), "a value in the file wins");
    }

    static void malformed() throws Exception {
        SettingsFile s = SettingsFile.in(new File(scratch, "bad"));
        write(s.file, "{ \"name\" : \"a \\\"b\\\" \\u00e9\" , \"n\": null }");
        check("a \"b\" \u00e9".equals(s.string("name")), s.string("name"));
        s.putString("x", "line\nbreak");
        check("line\nbreak".equals(s.string("x")), "a control character round-trips");
        check(text(s.file).contains("\"n\": null"), "null kept");
        write(s.file, "[1, 2]");
        check(s.string("x") == null, "an array is no settings file");
        boolean threw = false;
        try {
            s.putString("x", "y");
        } catch (IOException e) {
            threw = true;
        }
        check(threw && text(s.file).equals("[1, 2]"), "a malformed file is not overwritten");
    }
}
