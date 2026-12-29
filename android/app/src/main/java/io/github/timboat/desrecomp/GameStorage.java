package io.github.timboat.desrecomp;

import android.content.Context;
import android.os.Environment;
import android.os.StatFs;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;

/** Where the game files are: the app's folder in the phone's storage or on an SD card, and the move between them.
 *  Saves and settings always stay in the phone's storage. */
final class GameStorage {
    static final String EBOOT = "PS3_GAME/USRDIR/EBOOT.elf";
    private static final String PART = "game.part";

    interface Progress { void at(long done, long total); }

    static File phone(Context c) { return new File(c.getExternalFilesDir(null), "game"); }

    /** The game's folder on the SD card, or null without a usable card. */
    static File card(Context c) {
        final File[] dirs = c.getExternalFilesDirs(null);
        for (int i = 1; i < dirs.length; i++)
            if (dirs[i] != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(dirs[i]))
                    && Environment.isExternalStorageRemovable(dirs[i])) return new File(dirs[i], "game");
        return null;
    }

    static boolean has(File game) { return game != null && new File(game, EBOOT).isFile(); }

    /** Copies everything, compares every size, and only then removes the source. A copy that stops half way leaves
     *  the source as it was; the next one starts over. */
    static void move(File from, File to, Progress p) throws IOException {
        final File part = new File(to.getParentFile(), PART);
        delete(part);
        final List<File> files = new ArrayList<>();
        list(from, files);
        long total = 0, done = 0;
        for (File f : files) total += f.length();
        if (!part.mkdirs()) throw new IOException("cannot write to " + part.getParent());
        final long room = new StatFs(part.getPath()).getAvailableBytes();
        if (room < total + (64L << 20)) {
            delete(part);
            throw new IOException("not enough space: " + mb(total) + " MB needed, " + mb(room) + " MB free");
        }
        try {
            final byte[] buf = new byte[1 << 20];
            final int root = from.getPath().length() + 1;
            for (File f : files) {
                final File t = new File(part, f.getPath().substring(root));
                final File d = t.getParentFile();
                if (!d.isDirectory() && !d.mkdirs()) throw new IOException("cannot make " + d);
                try (InputStream in = new FileInputStream(f); FileOutputStream out = new FileOutputStream(t)) {
                    for (int n; (n = in.read(buf)) > 0; ) { out.write(buf, 0, n); done += n; p.at(done, total); }
                    out.getFD().sync();
                }
                if (t.length() != f.length()) throw new IOException("a short copy of " + f.getName());
            }
            delete(to);
            if (!part.renameTo(to)) throw new IOException("cannot rename " + part);
        } catch (IOException e) {
            delete(part);
            throw e;
        }
        delete(from);
    }

    static long mb(long bytes) { return bytes >> 20; }

    private static void list(File d, List<File> out) throws IOException {
        final File[] fs = d.listFiles();
        if (fs == null) throw new IOException("cannot read " + d);
        for (File f : fs) if (f.isDirectory()) list(f, out); else out.add(f);
    }

    private static void delete(File f) {
        final File[] fs = f.listFiles();
        if (fs != null) for (File x : fs) delete(x);
        f.delete();
    }
}
