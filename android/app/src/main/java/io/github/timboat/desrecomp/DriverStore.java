package io.github.timboat.desrecomp;

import android.content.Context;
import android.net.Uri;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.json.JSONArray;
import org.json.JSONObject;

/**
 * Drivers that came after the APK: downloaded from the GitHub projects below, or a file of the player's own. Each has a
 * folder in the app's private storage with its library and "info" (name, library, version). One with the id of a driver
 * in the APK takes that one's place until it is deleted.
 */
final class DriverStore {
    /** A project that publishes drivers as releases. */
    static final class Source {
        final String id, name, repo;
        final Pattern gpu, file;
        final String bundled;         // the release get_drivers.sh puts into the APK, or null
        String tag, url, sha;         // the newest release that fits, once looked up
        long size;
        Source(String id, String name, String repo, String gpu, String file, String bundled) {
            this.id = id; this.name = name; this.repo = repo; this.bundled = bundled;
            this.gpu = Pattern.compile(gpu); this.file = Pattern.compile(file);
        }
    }

    /** What is known to fit which GPU, the best first. */
    static final Source[] SOURCES = {
        new Source("a51", "PanVK A51", "soulexit/panvk-exynos9611", "Mali-G72\\b.*", "panvk-g72-exynos9611-[0-9.]+\\.zip", "v0.08"),
        new Source("kirin", "PanVK G76", "soulexit/panvk-kirin990", "Mali-G76\\b.*", "panvk-g76-kirin990-[0-9.]+\\.zip", null),
        new Source("soulexit", "PanVK soulexit", "soulexit/panvk-bifrost-soulexit", "Mali-G(52|72|76)\\b.*", "soulexit-panvk-[0-9.]+\\.zip", "v1.0.004"),
        new Source("jim", "PanVK Jim", "JimVulkan/mali-panvk", "Mali-G(31|51|52|57|68|71|72|76|77|78)\\b.*", "mali-panvk-[0-9][0-9a-z.-]*\\.zip", "v1.7.0"),
        new Source("turnip", "Turnip", "K11MCH1/AdrenoToolsDrivers", "Adreno.* [67][0-9][0-9]\\b.*", "Turnip_v[0-9.]+_R[0-9]+\\.zip", null),
    };
    private static final long MAX_ZIP = 64L << 20, MAX_LIB = 160L << 20;
    private static final Pattern LIB_NAME = Pattern.compile("[A-Za-z0-9_][A-Za-z0-9._-]{0,80}\\.so");

    private DriverStore() {}

    static File home(Context c) { return new File(c.getFilesDir(), "driver_store"); }

    static Source source(String id) {
        for (Source s : SOURCES) if (s.id.equals(id)) return s;
        return null;
    }

    /** Its name, library and version, or null when it is not there. */
    static Map<String, String> info(Context c, String id) {
        if (!id.matches("[a-z0-9-]{1,40}")) return null;
        File at = new File(home(c), id);
        Map<String, String> m = LauncherActivity.readIni(new File(at, "info"));
        String lib = m.get("lib");
        return lib != null && LIB_NAME.matcher(lib).matches() && new File(at, lib).isFile() ? m : null;
    }

    /** The player's own files. */
    static List<String> own(Context c) {
        List<String> out = new ArrayList<>();
        String[] have = home(c).list();
        if (have != null) {
            java.util.Arrays.sort(have);
            for (String id : have) if (id.startsWith("own-") && info(c, id) != null) out.add(id);
        }
        return out;
    }

    static void delete(Context c, String id) { if (info(c, id) != null) wipe(new File(home(c), id)); }

    private static void wipe(File d) {
        File[] in = d.listFiles();
        if (in != null) for (File f : in) f.delete();
        d.delete();
    }

    /** The GPU's name as its driver gives it ("Mali-G72"), or "". Not on the main thread. */
    static String gpu() {
        EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        int[] v = new int[2], n = new int[1];
        if (d == EGL14.EGL_NO_DISPLAY || !EGL14.eglInitialize(d, v, 0, v, 1)) return "";
        EGLContext x = EGL14.EGL_NO_CONTEXT;
        EGLSurface s = EGL14.EGL_NO_SURFACE;
        try {
            EGLConfig[] k = new EGLConfig[1];
            int[] want = { EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE };
            if (!EGL14.eglChooseConfig(d, want, 0, k, 0, 1, n, 0) || n[0] < 1) return "";
            x = EGL14.eglCreateContext(d, k[0], EGL14.EGL_NO_CONTEXT, new int[] { EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE }, 0);
            s = EGL14.eglCreatePbufferSurface(d, k[0], new int[] { EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE }, 0);
            if (!EGL14.eglMakeCurrent(d, s, s, x)) return "";
            String r = GLES20.glGetString(GLES20.GL_RENDERER);
            return r == null ? "" : r.trim();
        } finally {
            // the display is the whole process's, the launcher's own drawing included: it is not terminated
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
            if (s != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(d, s);
            if (x != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(d, x);
            EGL14.eglReleaseThread();
        }
    }

    interface Progress { void at(long done, long total); }

    /** Only GitHub and its file servers, only over https. */
    private static HttpURLConnection open(String url) throws IOException {
        for (int hop = 0; hop < 5; hop++) {
            URL at = new URL(url);
            String h = at.getHost();
            if (!at.getProtocol().equals("https") || !(h.equals("github.com") || h.equals("api.github.com") || h.endsWith(".githubusercontent.com")))
                throw new IOException("not a GitHub address");
            HttpURLConnection c = (HttpURLConnection) at.openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(15000); c.setReadTimeout(20000);
            c.setRequestProperty("User-Agent", "android-driver-page");
            int code = c.getResponseCode();
            if (code == 200) return c;
            String to = c.getHeaderField("Location");
            c.disconnect();
            if (code >= 300 && code < 400 && to != null) { url = new URL(at, to).toString(); continue; }
            throw new IOException(code == 403 || code == 429 ? "GitHub asks to wait, try again in an hour" : "GitHub answered " + code);
        }
        throw new IOException("too many redirects");
    }

    /** Finds the newest release of the project that has a package with a checksum. */
    static void lookUp(Source s) throws Exception {
        HttpURLConnection c = open("https://api.github.com/repos/" + s.repo + "/releases?per_page=10");
        String text;
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream o = new ByteArrayOutputStream();
            byte[] b = new byte[1 << 14];
            for (int n; (n = in.read(b)) > 0; ) { o.write(b, 0, n); if (o.size() > 8 << 20) throw new IOException("the list is too long"); }
            text = o.toString("UTF-8");
        } finally { c.disconnect(); }
        JSONArray all = new JSONArray(text);
        for (int i = 0; i < all.length(); i++) {
            JSONObject r = all.getJSONObject(i);
            if (r.optBoolean("draft")) continue;
            JSONArray files = r.getJSONArray("assets");
            for (int k = 0; k < files.length(); k++) {
                JSONObject f = files.getJSONObject(k);
                String sha = f.optString("digest", "");
                if (!s.file.matcher(f.getString("name")).matches() || !sha.matches("sha256:[0-9a-f]{64}")) continue;
                s.url = f.getString("browser_download_url"); s.sha = sha.substring(7); s.size = f.getLong("size");
                s.tag = r.getString("tag_name").replaceAll("[^A-Za-z0-9._-]", "");
                return;
            }
        }
        throw new IOException("no package with a checksum");
    }

    static void download(Context c, Source s, Progress p) throws Exception {
        if (s.url == null) throw new IOException("not looked up yet");
        if (s.size > MAX_ZIP) throw new IOException("the package is too large");
        File zip = new File(c.getCacheDir(), "driver.part");
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            HttpURLConnection h = open(s.url);
            try (InputStream in = h.getInputStream(); FileOutputStream o = new FileOutputStream(zip)) {
                byte[] b = new byte[1 << 16];
                long done = 0;
                for (int n; (n = in.read(b)) > 0; ) {
                    done += n;
                    if (done > MAX_ZIP) throw new IOException("the package is too large");
                    md.update(b, 0, n); o.write(b, 0, n); p.at(done, s.size);
                }
            } finally { h.disconnect(); }
            if (!hex(md.digest()).equals(s.sha)) throw new IOException("the checksum is wrong, nothing was installed");
            install(c, s.id, zip, s.name, s.tag);
        } finally { zip.delete(); }
    }

    /** A package (zip) or a bare library the player chose. Returns its id. */
    static String take(Context c, Uri from) throws Exception {
        File tmp = new File(c.getCacheDir(), "driver.part");
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            try (InputStream in = c.getContentResolver().openInputStream(from); FileOutputStream o = new FileOutputStream(tmp)) {
                if (in == null) throw new IOException("the file cannot be read");
                byte[] b = new byte[1 << 16];
                long done = 0;
                for (int n; (n = in.read(b)) > 0; ) {
                    if ((done += n) > MAX_LIB) throw new IOException("the file is too large");
                    md.update(b, 0, n); o.write(b, 0, n);
                }
            }
            String id = "own-" + hex(md.digest()).substring(0, 10);
            install(c, id, tmp, null, "");
            return id;
        } finally { tmp.delete(); }
    }

    private static String hex(byte[] d) {
        StringBuilder s = new StringBuilder();
        for (byte b : d) s.append(String.format("%02x", b));
        return s.toString();
    }

    /** Into a folder beside it first: a driver that is there already stays until the new one is whole. */
    private static void install(Context c, String id, File file, String name, String tag) throws Exception {
        File next = new File(home(c), "new"), at = new File(home(c), id);
        wipe(next);
        if (!next.mkdirs()) throw new IOException("no folder for the driver");
        try {
            String lib = null, title = null;
            byte[] head = new byte[4];
            try (FileInputStream in = new FileInputStream(file)) { if (in.read(head) != 4) throw new IOException("the file is empty"); }
            if (head[0] == 0x7F && head[1] == 'E') {
                lib = "libvulkan_own.so";
                try (InputStream in = new FileInputStream(file)) { copy(in, new File(next, lib)); }
            } else if (head[0] == 'P' && head[1] == 'K') {
                List<String> libs = new ArrayList<>();
                String named = null;
                try (ZipInputStream z = new ZipInputStream(new FileInputStream(file))) {
                    for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                        String n = e.getName();
                        if (n.equals("meta.json")) {
                            byte[] b = new byte[1 << 14];
                            int len = 0;
                            for (int k; len < b.length && (k = z.read(b, len, b.length - len)) > 0; ) len += k;
                            JSONObject m = new JSONObject(new String(b, 0, len, "UTF-8"));
                            named = m.optString("libraryName", null); title = m.optString("name", null);
                        } else if (LIB_NAME.matcher(n).matches() && libs.size() < 8) {     // no folders: a name cannot lead out of here
                            copy(z, new File(next, n));
                            libs.add(n);
                        }
                    }
                }
                if (named != null && libs.contains(named)) lib = named;
                else for (String n : libs) if (lib == null && n.contains("vulkan")) lib = n;
                if (lib == null) throw new IOException("there is no Vulkan driver in this file");
            } else throw new IOException("this is neither a zip nor a library");
            check(new File(next, lib));
            if (name == null) name = title == null || title.trim().isEmpty() ? "Own driver" : title;
            name = name.replaceAll("[\\r\\n=#]", " ").trim();
            if (name.length() > 48) name = name.substring(0, 48);
            try (FileOutputStream o = new FileOutputStream(new File(next, "info"))) {
                o.write(("name=" + name + "\nlib=" + lib + "\ntag=" + tag + "\n").getBytes("UTF-8"));
                o.getFD().sync();
            }
            File[] made = next.listFiles();
            if (made != null) for (File f : made) f.setReadOnly();
            wipe(at);
            if (!next.renameTo(at)) throw new IOException("the driver could not be put in place");
        } finally { wipe(next); }
    }

    private static void copy(InputStream in, File to) throws IOException {
        try (FileOutputStream o = new FileOutputStream(to)) {
            byte[] b = new byte[1 << 16];
            long done = 0;
            for (int n; (n = in.read(b)) > 0; ) {
                if ((done += n) > MAX_LIB) throw new IOException("the library is too large");
                o.write(b, 0, n);
            }
        }
    }

    /** A 64-bit ARM library with Android's driver entry ("HMI"): a driver for a PC or for Termux only would not open. */
    private static void check(File lib) throws IOException {
        byte[] mark = { 0, 'H', 'M', 'I', 0 }, b = new byte[1 << 16];
        try (InputStream in = new FileInputStream(lib)) {
            int n = in.read(b), keep = 0;
            if (n < 64 || b[0] != 0x7F || b[1] != 'E' || b[2] != 'L' || b[3] != 'F' || b[4] != 2 || (b[18] & 0xFF) != 183)
                throw new IOException("the driver is not for a 64-bit ARM phone");
            for (; n > 0; n = in.read(b, keep, b.length - keep)) {
                int end = keep + n;
                for (int i = 0; i + mark.length <= end; i++) {
                    int k = 0;
                    while (k < mark.length && b[i + k] == mark[k]) k++;
                    if (k == mark.length) return;
                }
                keep = Math.min(mark.length - 1, end);
                System.arraycopy(b, end - keep, b, 0, keep);
            }
        }
        throw new IOException("this library is not an Android Vulkan driver");
    }
}
