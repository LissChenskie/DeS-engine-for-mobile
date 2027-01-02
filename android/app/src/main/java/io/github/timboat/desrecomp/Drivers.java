package io.github.timboat.desrecomp;

import android.content.Context;
import android.system.Os;
import android.util.Log;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * The Vulkan drivers the APK brings besides the phone's own (android/drivers/README.md): PanVK builds that need no root.
 * More of them come from the Drivers page (DriverStore).
 * The chosen package is unpacked into the app's private storage, only that one is kept, and android/drivers opens it.
 *
 * The mark: a driver can fail before there is a picture, or take the whole phone down. A file named after it is written
 * before the game starts and removed by the Vulkan backend after 120 frames; the next start that finds it goes back to
 * the phone's driver and says so.
 */
final class Drivers {
    static final String KEY = "DES_VK_DRIVER";
    private static final String LIB = "libvulkan_panfrost.so";
    private static final String[] IDS = { "a51", "soulexit", "jim" };
    private static final String[] NAMES = { "PanVK A51", "PanVK soulexit", "PanVK JimVulkan" };

    private Drivers() {}

    private static File home(Context c) { return new File(c.getFilesDir(), "drivers"); }
    private static File mark(Context c) { return new File(home(c), "starting"); }

    static String name(Context c, String id) {
        for (int i = 0; i < IDS.length; i++) if (IDS[i].equals(id)) return NAMES[i];
        Map<String, String> m = DriverStore.info(c, id);
        return m != null && m.get("name") != null ? m.get("name") : id;
    }

    /** In the APK, downloaded, or the player's own. */
    static boolean has(Context c, String id) { return DriverStore.info(c, id) != null || available(c).contains(id); }

    /** The packages in this APK. */
    static List<String> available(Context c) {
        List<String> out = new ArrayList<>();
        try {
            String[] have = c.getAssets().list("drivers");
            for (String id : IDS) for (String f : have) if (f.equals(id + ".zip")) out.add(id);
        } catch (Exception e) { /* none */ }
        return out;
    }

    /** The driver whose last start never reached a picture, or null. */
    static String failed(Context c) {
        File m = mark(c);
        if (!m.isFile()) return null;
        try (InputStream in = new java.io.FileInputStream(m)) {
            byte[] b = new byte[64];
            int n = in.read(b);
            return n > 0 ? new String(b, 0, n, "UTF-8").trim() : "?";
        } catch (Exception e) { return "?"; }
    }

    static void clearFailed(Context c) { mark(c).delete(); }

    /** Before the game's code runs: the environment android/drivers/vk_driver_open.cpp reads. */
    static void prepare(Context c, File dir) {
        String id = "";
        for (String f : new String[] { "launcher.ini", "des.ini" }) {
            Map<String, String> m = LauncherActivity.readIni(new File(dir, f));
            if (m.containsKey(KEY)) id = m.get(KEY);
        }
        if (id.isEmpty() || !has(c, id)) return;
        String bad = failed(c);
        if (bad != null) { Log.w("DeS", "driver " + bad + " did not reach a picture last time: the phone's driver"); return; }
        try {
            Map<String, String> got = DriverStore.info(c, id);
            File at = got != null ? new File(DriverStore.home(c), id) : unpack(c, id);
            if (got != null) Os.setenv("DES_VK_DRIVER_LIB", got.get("lib"), true);
            try (FileOutputStream o = new FileOutputStream(mark(c))) {
                o.write(id.getBytes("UTF-8"));
                o.getFD().sync();       // it has to outlive a phone that hangs
            }
            Os.setenv("DES_VK_DRIVER_DIR", at.getPath() + "/", true);
            Os.setenv("DES_VK_HOOK_DIR", c.getApplicationInfo().sourceDir + "!/lib/arm64-v8a", true);
            Os.setenv("DES_VK_DRIVER_MARK", mark(c).getPath(), true);
        } catch (Exception e) {
            clearFailed(c);
            Log.e("DeS", "driver " + id, e);
        }
    }

    private static File unpack(Context c, String id) throws Exception {
        File at = new File(home(c), id), lib = new File(at, LIB), stamp = new File(at, "version");
        String want = String.valueOf(c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime);
        if (lib.isFile() && stamp.isFile() && want.equals(LauncherActivity.readIni(stamp).get("apk"))) return at;
        File[] old = home(c).listFiles();
        if (old != null) for (File d : old) {
            File[] in = d.listFiles();
            if (in != null) for (File f : in) f.delete();
            d.delete();
        }
        if (!at.isDirectory() && !at.mkdirs()) throw new java.io.IOException("no folder " + at);
        boolean found = false;
        try (ZipInputStream z = new ZipInputStream(c.getAssets().open("drivers/" + id + ".zip"))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                if (!e.getName().equals(LIB)) continue;     // the one file that is used, by its exact name
                try (FileOutputStream o = new FileOutputStream(lib)) {
                    byte[] b = new byte[1 << 16];
                    for (int n; (n = z.read(b)) > 0; ) o.write(b, 0, n);
                }
                found = true;
            }
        }
        if (!found) throw new java.io.IOException("no " + LIB + " in " + id);
        lib.setReadOnly();
        try (FileOutputStream o = new FileOutputStream(stamp)) { o.write(("apk=" + want + "\n").getBytes("UTF-8")); }
        return at;
    }
}
