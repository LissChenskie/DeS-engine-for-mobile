package io.github.timboat.desrecomp;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.Bundle;
import android.provider.Settings;
import android.os.Environment;
import android.os.Build;
import android.net.Uri;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The first screen: the choices the desktop launchers offer that make sense on a phone or a handheld (the game
 * mode, the frame rate, a few picture filters), then Play. The choices are kept in files/launcher.ini, KEY=VALUE
 * lines that android_main.cpp applies before files/des.ini -- so a des.ini still overrides any of them, and the
 * screen says so when it does. Drawn by hand like TouchControls (no layout files); a D-pad or stick moves, A or
 * Enter chooses, Start plays; touch works on every choice.
 *
 * The game cannot be started twice in one process (SDL's native side), so once DeSActivity runs this screen
 * hands over to it at once. To change a choice, close the game from the recent-apps list and open it again.
 */
public class LauncherActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (DeSActivity.sStarted) { play(); return; }
        // The whole screen, under the system bars and into a cutout's edge, with the bars hidden.
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(lp);
        // The shell APK with no game yet: the guided first run (SetupScreen), until the library is there.
        if (!GameLibrary.isBundled(this) && !(new File(GameLibrary.gameDir(this), "PS3_GAME/USRDIR/EBOOT.elf").isFile()
                && GameLibrary.haveLibrary(this))) {
            setup = new SetupScreen(this);
            setContentView(setup);
            setup.requestFocus();
        } else setContentView(screen = new Screen(this));
        hideBars();
    }

    private SetupScreen setup;
    private Screen screen;
    private static final int PICK_DRIVER = 71;

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == PICK_DRIVER && screen != null && result == RESULT_OK && data != null && data.getData() != null) screen.driverFile(data.getData());
        if (request == SetupScreen.PICK && setup != null)
            setup.picked(result == RESULT_OK && data != null ? data.getData() : null);
    }

    private void hideBars() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideBars();
    }

    /** Back from the system's "All files access" page: the screen looks again. */
    @Override
    protected void onRestart() {
        super.onRestart();
        if (!DeSActivity.sStarted) recreate();
    }

    void play() {
        startActivity(new Intent(this, DeSActivity.class));
        finish();
    }

    /** One row of the screen: a setting and its choices. A choice's value "" writes no line (the game's default). */
    static final class Opt {
        final String title, key;
        final String[] labels, values, hints;
        final boolean[] off;          // a choice that cannot be taken now (boss rush without its files)
        int sel;
        String driver;                // a row of the Drivers page: its buttons do something, they are not a setting
        final RectF[] chip;
        Opt(String title, String key, String[] labels, String[] values, String[] hints) {
            this.title = title; this.key = key; this.labels = labels; this.values = values; this.hints = hints;
            off = new boolean[labels.length];
            chip = new RectF[labels.length];
            for (int i = 0; i < chip.length; i++) chip[i] = new RectF();
        }
    }

    static Map<String, String> readIni(File f) {
        Map<String, String> m = new HashMap<>();
        if (f == null || !f.isFile()) return m;
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                int eq = line.indexOf('=');
                if (line.isEmpty() || line.startsWith("#") || eq <= 0) continue;
                m.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
            }
        } catch (Exception e) { /* an unreadable file is an empty one */ }
        return m;
    }

    /** Phones whose GPU cannot draw 720p in time: the Galaxy A51's Exynos 9611 (Mali-G72 MP3) and its class. */
    static boolean midRange(Context c) {
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        ((ActivityManager) c.getSystemService(ACTIVITY_SERVICE)).getMemoryInfo(m);
        return Build.HARDWARE.contains("9611") || Build.MODEL.startsWith("SM-A51") || m.totalMem < (7L << 30);
    }

    final class Screen extends View {
        // Bone on near-black with one muted gold: the game's own menu colours, nothing brighter.
        static final int BG = 0xFF0A0B0D, INK = 0xFFD9D3C5, DIM = 0xFF8A857A, GOLD = 0xFFC9A961, LINE = 0xFF34322D,
                WARN = 0xFFD08A5A;

        private final List<Opt> opts = new ArrayList<>();
        private final File dir;
        private final boolean haveGame, haveBossRush;
        private final boolean haveLib, needAccess;   // the shell APK (GameLibrary): no game code of its own
        private final List<String> overridden = new ArrayList<>();
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Typeface serif = Typeface.create(Typeface.SERIF, Typeface.NORMAL);
        private final Typeface sans = Typeface.create("sans-serif-medium", Typeface.NORMAL);
        private final RectF playBtn = new RectF();
        private Bitmap art;
        private Opt storage;          // where the game files are; null when they are in neither of the app's folders
        private final List<Opt> all = new ArrayList<>();       // every row; opts is the page on the screen
        private Opt fsr;                 // its choices set the row Resolution
        private final String[] FSR_SIZES = { null, "840p", "720p", "660p", "540p", "360p", null };
        private Opt page, preset;     // which page; the graphics rows set together
        private Opt battery, background;   // switches of the system, not lines of the settings file (Background)
        private File card;
        private int asked = -1;       // the storage choice waiting for its second tap
        private volatile String moving, moveError;
        private String driverFailed;  // the driver whose last start gave no picture
        private int focus;            // a row of opts, or opts.size() = Play
        private float u = 40;         // a twentieth of the height, in pixels

        Screen(Context ctx) {
            super(ctx);
            setFocusable(true);
            setFocusableInTouchMode(true);
            setDefaultFocusHighlightEnabled(false);   // the screen marks its own focused row
            dir = getExternalFilesDir(null);
            final File gameDir = GameLibrary.gameDir(ctx);
            haveGame = new File(gameDir, "PS3_GAME/USRDIR/EBOOT.elf").isFile();
            haveLib = GameLibrary.haveLibrary(ctx);
            needAccess = (!haveGame || !haveLib) && !GameLibrary.isBundled(ctx)
                    && Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager();
            haveBossRush = new File(dir, "game_bossrush/PS3_GAME/USRDIR/PARAM/GAMEPARAM/gameparamna.parambnd.dcx").isFile()
                    && new File(dir, "bossrush/timer_font.bin").isFile();

            Opt game = new Opt("Game", "DES_BOSS_RUSH",
                    new String[] { "Normal", "Boss rush" }, new String[] { "", "1" },
                    new String[] { "The game as it is, with your normal saves.",
                            haveBossRush ? "Every boss in a row against the clock. It keeps saves of its own: your normal ones are not used."
                                         : "Not on this device yet: run android/push_bossrush.sh on the computer that built the app." });
            game.off[1] = !haveBossRush;
            opts.add(game);
            opts.add(new Opt("Frame rate", "DES_FPS",
                    new String[] { "30", "40", "60" }, new String[] { "30", "40", "60" },
                    new String[] { "The console's own rate. The least heat and battery use.",
                            "Even on a 120 Hz screen, and most handhelds hold it everywhere. A good first choice.",
                            "Holds in quiet places; busy areas drop below it on today's phones." }));
            opts.add(new Opt("Anti-aliasing", "PS3_AA",
                    new String[] { "Off", "FXAA", "SMAA" }, new String[] { "", "fxaa", "smaa" },
                    new String[] { "The picture as the game draws it.",
                            "Smooths jagged edges for very little GPU time.",
                            "Smooths edges and keeps more detail than FXAA. Costs a little more." }));
            opts.add(new Opt("Sharpen", "PS3_SHARPEN",
                    new String[] { "Off", "Light", "Strong" }, new String[] { "", "0.3", "0.6" },
                    new String[] { "No sharpening.",
                            "A little crispness on a small screen.",
                            "More crispness. Can make fine texture look gritty." }));
            opts.add(new Opt("Texture filtering", "PS3_ANISO",
                    new String[] { "Game's", "4x", "16x" }, new String[] { "", "4", "16" },
                    new String[] { "The game's own filtering.",
                            "Floors and walls stay sharp at a distance.",
                            "The sharpest ground. Usually free on a recent GPU." }));
            opts.add(new Opt("Screen rate", "DES_DISPLAY_HZ",
                    new String[] { "120 Hz", "System" }, new String[] { "", "0" },
                    new String[] { "Asks for the screen's 120 Hz mode when it has one: a late frame is shown sooner.",
                            "Leaves the screen at the rate the system picks." }));
            opts.add(2, new Opt("Resolution", "DES_RES_SCALE",
                    new String[] { "1080p", "900p", "840p", "720p", "660p", "540p", "480p", "360p" },
                    new String[] { "1080p", "900p", "840p", "720p", "660p", "540p", "480p", "360p" },
                    new String[] { "The screen's own height. More than twice the GPU work of 720p: slow on a Galaxy A51.",
                            "Half as much work again as 720p.",
                            "A third more work than 720p.",
                            "The console's own size. For fast phones.",
                            "A little less work than 720p.",
                            "960x544-class picture: close to half the GPU work of 720p.",
                            "For mid-range GPUs such as the Galaxy A51's Mali-G72.",
                            "The least GPU work. Small text gets hard to read." }));
            opts.get(2).sel = midRange(ctx) ? 5 : 3;
            opts.add(new Opt("New engine", "DES_ENGINE2",
                    new String[] { "On", "Off" }, new String[] { "", "0" },
                    new String[] { "The rewritten drawing path.",
                            "Drawing goes the old way. For when the picture is wrong." }));
            opts.add(new Opt("Shadow size", "DES_SHADOW_RES",
                    new String[] { "1024", "Game's", "3072", "4096" }, new String[] { "1024", "", "3072", "4096" },
                    new String[] { "A quarter of the shadow map's pixels: the least GPU work, coarser shadow edges.",
                            "2048, as on the console.",
                            "Finer shadow edges, more than twice the pixels to draw.",
                            "The finest edges. For fast GPUs only." }));
            opts.get(opts.size() - 1).sel = 1;
            opts.add(new Opt("Shadow blur", "DES_SHADOW_SOFT",
                    new String[] { "Off", "Soft", "Softer" }, new String[] { "", "1", "2" },
                    new String[] { "The game's own shadow edges.",
                            "Blurs the edges a little.",
                            "Blurs them more. Costs the most GPU time." }));
            opts.add(new Opt("FPS counter", "DES_SHOW_FPS",
                    new String[] { "On", "Off" }, new String[] { "1", "0" },
                    new String[] { "Frames a second in the top left corner.", "No counter." }));
            battery = new Opt("Battery saving", "",
                    new String[] { "On", "Off for the game" }, new String[] { "", "" },
                    new String[] { "The phone may put the game to sleep while it is not on the screen.",
                            "The phone leaves the game alone in the background. It does not raise the frame rate." });
            background = new Opt("Background", "",
                    new String[] { "Limited", "None" }, new String[] { "", "" },
                    new String[] { "The phone stops the game's background work. Choose None, then Battery on the page that opens.",
                            "The game's background work is not limited." });
            opts.add(battery);
            opts.add(background);
            system();
            card = GameStorage.card(ctx);
            if (haveGame && (gameDir.equals(GameStorage.phone(ctx)) || gameDir.equals(card))) {
                storage = new Opt("Game files", "",
                        new String[] { "Phone", "SD card" }, new String[] { "", "" },
                        new String[] { "In the phone's own storage, the fastest place.",
                                card == null ? "No SD card in this device."
                                             : "On the SD card. Loading takes longer; use a fast card (A1 or better)." });
                storage.sel = gameDir.equals(card) ? 1 : 0;
                storage.off[1] = card == null;
                opts.add(storage);
            }

            graphics();
            Map<String, String> ini = readIni(new File(dir, "launcher.ini"));
            for (Opt o : all) {
                String v = o.key.isEmpty() ? null : ini.get(o.key);
                if (v == null) continue;
                for (int i = 0; i < o.values.length; i++) if (o.values[i].equals(v) && !o.off[i]) o.sel = i;
            }
            String chosen = ini.get(Drivers.KEY);
            driver = chosen != null && Drivers.has(ctx, chosen) ? chosen : "";
            driverFailed = Drivers.failed(ctx);
            if (driverFailed != null) {      // back to the phone's driver, until it is chosen again
                driver = "";
                save();
                Drivers.clearFailed(ctx);
            }
            Map<String, String> des = readIni(new File(dir, "des.ini"));
            for (Opt o : all) if (des.containsKey(o.key)) overridden.add(o.title);
            if (des.containsKey(Drivers.KEY)) overridden.add("Video driver");
            fsrNow();
            presetNow();

            try {
                File pic = new File(gameDir, "PS3_GAME/PIC1.PNG");   // the disc's own picture, read from your game files
                if (pic.isFile()) {
                    BitmapFactory.Options bo = new BitmapFactory.Options();
                    bo.inSampleSize = 2;
                    art = BitmapFactory.decodeFile(pic.getPath(), bo);
                }
            } catch (Throwable t) { art = null; }
            focus = needAccess || (haveGame && haveLib) ? opts.size() : 0;
        }

        private void save() {
            try (FileWriter w = new FileWriter(new File(dir, "launcher.ini"))) {
                w.write("# Written by the app's first screen. des.ini beside it overrides these lines.\n");
                for (Opt o : all) if (!o.key.isEmpty() && !o.values[o.sel].isEmpty()) w.write(o.key + "=" + o.values[o.sel] + "\n");
                if (!driver.isEmpty()) w.write(Drivers.KEY + "=" + driver + "\n");
            } catch (Exception e) { /* the game then starts with its defaults */ }
        }

        private void choose(Opt o, int i) {
            if (i < 0 || i >= o.labels.length || o.off[i]) return;
            if (o == storage) { moveGame(i); return; }
            if (o == battery) {
                if (i == 1 && !Background.free(getContext())) Background.askFree(LauncherActivity.this);
                else if (i == 0 && Background.free(getContext())) Background.listOfApps(LauncherActivity.this);
                return;
            }
            if (o == background) { if (i != o.sel) Background.appPage(LauncherActivity.this); return; }
            if (o == page) {
                o.sel = i;
                if (i == 3) { driverRows(); if (!looked) lookForDrivers(); }
                show(i); focus = 0; invalidate();
                return;
            }
            if (o.driver != null) { o.sel = i; driverChip(o, i); return; }
            if (o == preset) {
                if (i >= PRESETS.length) return;               // "Own" is what the rows below make
                for (int k = 0; k < PRESET_KEYS.length; k++) set(PRESET_KEYS[k], PRESETS[i][k]);
            }
            if (o == fsr && FSR_SIZES[i] != null) set("DES_RES_SCALE", FSR_SIZES[i]);
            o.sel = i;
            fsrNow();
            presetNow();
            save();
            invalidate();
        }

        // ---- the page of the picture: the game's full picture unless something is chosen here
        private final String[] PRESET_KEYS = { "DES_MOTION_BLUR", "DES_DOF", "DES_DETAIL", "DES_SHADOW_RES", "DES_SHADOW_SOFT", "PS3_AA", "PS3_SHARPEN",
                "DES_SHADOWS", "DES_GLOW", "DES_HAZE", "DES_TEX" };
        private final String[][] PRESETS = {
                { "", "", "", "", "", "", "", "", "", "", "" },                 // Full
                { "", "", "1", "", "", "", "", "", "", "", "" },                // Light: nothing one would see
                { "0", "0", "2", "1024", "", "", "", "", "", "0", "" },        // Fast
                { "0", "0", "3", "1024", "", "", "", "near", "0", "0", "1" } }; // Least

        private void graphics() {
            preset = new Opt("Picture", "", new String[] { "Full", "Light", "Fast", "Least", "Own" }, new String[] { "", "", "", "", "" },
                    new String[] { "The game's whole picture.",
                            "Leaves out only what is a few pixels big far away.",
                            "No motion blur, no depth of field, no heat haze, smaller shadow map, fewer tiny things far away.",
                            "Also no glow, shadows only near you, coarser textures. The least work without a lower resolution.",
                            "Set by the rows below." });
            Opt blur = new Opt("Motion blur", "DES_MOTION_BLUR", new String[] { "On", "Off" }, new String[] { "", "0" },
                    new String[] { "As the game has it.", "A sharp picture while the camera turns, and less GPU work just then." });
            Opt dof = new Opt("Depth of field", "DES_DOF", new String[] { "On", "Off" }, new String[] { "", "0" },
                    new String[] { "What is far away is blurred, as the game has it.", "Far away is sharp too. A little less GPU work." });
            Opt detail = new Opt("Far details", "DES_DETAIL", new String[] { "All", "Fewer", "Few", "Fewest" }, new String[] { "", "1", "2", "3" },
                    new String[] { "Everything is drawn.",
                            "Things under 4 pixels are left out, and their shadows.",
                            "Things under 10 pixels are left out. May be seen when they appear.",
                            "Things under 20 pixels are left out. Small things are seen to appear." });
            Opt glow = new Opt("Glow", "DES_GLOW", new String[] { "On", "Off" }, new String[] { "", "0" },
                    new String[] { "Light spreads around what is bright.", "No glow around fires and the sky. Changes the look; saves little." });
            Opt haze = new Opt("Heat haze", "DES_HAZE", new String[] { "On", "Off" }, new String[] { "", "0" },
                    new String[] { "The air over a fire shimmers.", "It does not. The world is then not copied twice a frame: less GPU work near fires." });
            Opt shadows = new Opt("Shadows", "DES_SHADOWS", new String[] { "All", "Near", "Off" }, new String[] { "", "near", "off" },
                    new String[] { "Shadows near and far.", "Only near you: far away everything is lit. About half the shadow work.", "No cast shadows at all. The largest saving here, and the plainest picture." });
            Opt depth = new Opt("Shadow depth", "VK_SHADOW16", new String[] { "24 bit", "16 bit" }, new String[] { "", "1" },
                    new String[] { "As the game has it.", "Half the memory traffic for shadows. Stripes on lit walls mean: go back to 24 bit." });
            Opt tex = new Opt("Textures", "DES_TEX", new String[] { "Full", "Half", "Quarter" }, new String[] { "", "1", "2" },
                    new String[] { "The game's own.", "Read at half size: less memory traffic, softer walls and clothes.", "At a quarter: plainly blurred." });
            Opt shape = new Opt("Screen", "DES_SCREEN", new String[] { "16:9", "Whole screen" }, new String[] { "", "window" },
                    new String[] { "The console's shape, with black bars at the sides.",
                            "Edge to edge, under the camera hole too, and you see more at the sides. Nothing is stretched." });
            fsr = new Opt("FSR 1.0 upscaling", "DES_FSR", new String[] { "Off", "Ultra", "Quality", "Balanced", "Fast", "Fastest", "Own" },
                    new String[] { "", "1", "1", "1", "1", "1", "1" },
                    new String[] { "The game is drawn in the size chosen above and enlarged by a plain filter. The fastest: FSR itself costs frames.",
                            "Ultra quality: drawn in 840p. The sharpest and the slowest.",
                            "Quality: drawn in 720p. Sharp, somewhat slower than plain 720p.",
                            "Balanced: drawn in 660p.",
                            "Performance: drawn in 540p. Softer, faster.",
                            "Ultra performance: drawn in 360p. Blurred far away, the fastest with FSR.",
                            "FSR with the size chosen in the row Resolution." });
            Opt fsrSharp = new Opt("FSR sharpness", "DES_FSR_SHARP", new String[] { "Off", "Low", "Medium", "High" }, new String[] { "0", "1", "", "3" },
                    new String[] { "Only enlarged, not sharpened.", "A little sharper.", "The usual choice.", "Very crisp; edges may look hard. Needs FSR, as the whole row does." });
            fsrSharp.sel = 2;
            Opt fsrOut = new Opt("FSR work", "DES_FSR_OUT", new String[] { "Saving", "Full" }, new String[] { "", "panel" },
                    new String[] { "FSR enlarges part of the way, the screen does the rest. Looks nearly the same and is faster.",
                            "FSR enlarges to the screen's full size. Costs noticeably more frames." });
            List<Opt> pic = new ArrayList<>();
            List<Opt> fx = new ArrayList<>();
            pic.add(preset); take("DES_RES_SCALE", pic); pic.add(shape); pic.add(fsr); pic.add(fsrSharp); pic.add(fsrOut);
            take("PS3_AA", pic); take("PS3_SHARPEN", pic); take("PS3_ANISO", pic); pic.add(tex); pic.add(detail);
            fx.add(shadows); take("DES_SHADOW_RES", fx); take("DES_SHADOW_SOFT", fx); fx.add(depth);
            fx.add(blur); fx.add(dof); fx.add(glow); fx.add(haze);
            page = new Opt("Settings", "", new String[] { "Game", "Picture", "Effects", "Drivers" }, new String[] { "", "", "", "" },
                    new String[] { "How the game runs.", "Size, sharpness, and a choice for everything at once.", "Shadows, light and blur: what may be left out for more frames.",
                            "The driver of the video chip: the phone's own, one from GitHub, or a file of yours." });
            first = new ArrayList<>(opts); second = pic; third = fx;
            all.add(page); all.addAll(first); all.addAll(second); all.addAll(third);
            show(0);
        }
        private List<Opt> first, second, third;
        private final List<Opt> fourth = new ArrayList<>();    // the drivers, made anew whenever something about them changes
        private String driver = "", gpu = "", driverNote, deleting;
        private boolean looked, driverBad;
        private volatile boolean looking;
        private volatile String loading;

        private Opt driverRow(String id, String title, String[] chips, String[] hints) {
            Opt o = new Opt(title, "", chips, new String[chips.length], hints);
            o.driver = id;
            for (Opt was : fourth) if (id.equals(was.driver) && was.sel < chips.length) o.sel = was.sel;
            return o;
        }

        private void driverRows() {
            final Context ctx = getContext();
            final List<Opt> rows = new ArrayList<>();
            final List<String> inApk = Drivers.available(ctx);
            final String risk = " An open test driver, no root. If no picture comes, the next start uses the phone's driver.";
            rows.add(driverRow("", "Phone's driver", new String[] { driver.isEmpty() ? "In use" : "Use" },
                    new String[] { gpu.isEmpty() ? "The driver the phone came with." : "The driver the phone came with. Video chip: " + gpu + "." }));
            boolean any = false;
            for (DriverStore.Source s : DriverStore.SOURCES) {
                final Map<String, String> got = DriverStore.info(ctx, s.id);
                final boolean apk = inApk.contains(s.id), have = got != null || apk, mine = driver.equals(s.id);
                final boolean fits = !gpu.isEmpty() && s.gpu.matcher(gpu).matches();
                if (!fits && !mine && got == null && !(gpu.isEmpty() && apk)) continue;
                final String tag = got != null ? got.get("tag") : apk ? s.bundled : "";
                final boolean newest = s.tag != null && s.tag.equals(tag);
                final String load = s.tag == null ? "GitHub: ?" : newest ? "Newest" : (have ? "Update " : "Download ") + s.tag;
                final String from = s.name + (have ? " " + tag : "") + ", github.com/" + s.repo + ".";
                final Opt o = driverRow(s.id, s.name, new String[] { mine ? "In use" : "Use", load, "Delete" },
                        new String[] { from + (fits && !any ? " The first choice for " + gpu + "." : "") + risk,
                                s.tag == null ? from + " GitHub has not been asked yet." : newest ? from + " There is nothing newer."
                                        : from + " " + s.tag + ", " + Math.max(1, s.size >> 20) + " MB.",
                                "Deletes the downloaded driver." + (apk ? " The one that came with the app stays." : "") });
                o.off[0] = !have; o.off[1] = s.tag == null || newest; o.off[2] = got == null;
                if (o.off[o.sel]) o.sel = !o.off[0] ? 0 : 1;
                any |= fits;
                rows.add(o);
            }
            for (String id : DriverStore.own(ctx)) {
                final String name = Drivers.name(ctx, id);
                rows.add(driverRow(id, name.length() > 15 ? name.substring(0, 14) + "…" : name, new String[] { driver.equals(id) ? "In use" : "Use", "Delete" },
                        new String[] { name + ", your own file." + risk, "Deletes " + name + " from the app. Your file stays." }));
            }
            rows.add(driverRow("+file", "Your own driver", new String[] { "Choose file" },
                    new String[] { "A driver package (.zip, as for AdrenoTools) or a library (.so). Only take drivers from people you trust." }));
            rows.add(driverRow("+look", "On GitHub", new String[] { "Look again" },
                    new String[] { gpu.isEmpty() || any ? "Looks for newer drivers for this phone's video chip." : "No known open driver fits " + gpu + "." }));
            fourth.clear(); fourth.addAll(rows);
            if (page.sel == 3) { show(3); if (focus > opts.size()) focus = opts.size(); }
        }

        private void note(String text, boolean bad) { driverNote = text; driverBad = bad; driverRows(); invalidate(); }

        private void driverChip(Opt o, int i) {
            final String id = o.driver;
            final String wanted = o.labels[i];
            if (!wanted.equals("Delete")) deleting = null;
            if (loading != null) { invalidate(); return; }
            driverNote = null;
            if (id.equals("+file")) {
                Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                try { startActivityForResult(pick, PICK_DRIVER); } catch (Exception e) { note("This phone has no file chooser.", true); }
            } else if (id.equals("+look")) lookForDrivers();
            else if (i == 0) { driver = id; driverFailed = null; save(); note(null, false); }
            else if (wanted.equals("Delete")) {
                if (!id.equals(deleting)) { deleting = id; note("Delete this driver? Tap Delete again.", false); return; }
                deleting = null;
                DriverStore.delete(getContext(), id);
                if (driver.equals(id) && !Drivers.has(getContext(), id)) driver = "";
                save(); note("Deleted.", false);
            } else {
                final DriverStore.Source s = DriverStore.source(id);
                if (s != null) inBackground("Downloading " + s.name + " " + s.tag + " ...", () -> {
                    final long[] shown = { -1 };
                    DriverStore.download(getContext(), s, (done, total) -> {
                        final long pct = total <= 0 ? 0 : done * 100 / total;
                        if (pct == shown[0]) return;
                        shown[0] = pct;
                        loading = "Downloading " + s.name + " " + s.tag + ": " + pct + "%";
                        postInvalidate();
                    });
                    return s.name + " " + s.tag + " is ready. Press Use to play with it.";
                });
            }
        }

        void driverFile(Uri file) {
            inBackground("Reading the file ...", () -> Drivers.name(getContext(), DriverStore.take(getContext(), file)) + " is ready. Press Use to play with it.");
        }

        private void inBackground(String what, java.util.concurrent.Callable<String> work) {
            if (loading != null) return;
            loading = what;
            new Thread(() -> {
                String text; boolean bad = false;
                try { text = work.call(); } catch (Exception e) { text = "It did not work: " + e.getMessage(); bad = true; }
                final String t = text; final boolean b = bad;
                runOnUiThread(() -> { loading = null; note(t, b); });
            }, "driver").start();
            invalidate();
        }

        /** Which video chip this is, and what GitHub has for it. */
        private void lookForDrivers() {
            if (looking) return;
            looking = looked = true;
            new Thread(() -> {
                String g = gpu, bad = null;
                if (g.isEmpty()) try { g = DriverStore.gpu(); } catch (Exception e) { /* stays unknown */ }
                final String name = g;
                runOnUiThread(() -> { gpu = name; note(null, false); });
                int found = 0;
                for (DriverStore.Source s : DriverStore.SOURCES) {
                    if (!s.gpu.matcher(name).matches()) continue;
                    try { DriverStore.lookUp(s); found++; }
                    catch (java.net.UnknownHostException e) { bad = "no connection to GitHub"; }
                    catch (Exception e) { bad = s.name + ": " + e.getMessage(); }
                }
                final String text = bad != null ? "Not everything could be looked up: " + bad + "."
                        : name.isEmpty() ? "The video chip could not be recognised." : found == 0 ? "No known open driver fits " + name + "."
                        : "Video chip: " + name + ". Drivers for it on GitHub: " + found + ".";
                final boolean b = bad != null;
                runOnUiThread(() -> { looking = false; note(text, b); });
            }, "driver-look").start();
            invalidate();
        }

        /** Moves the row of that setting to another page. */
        private void take(String key, List<Opt> to) {
            for (Opt o : opts) if (o.key.equals(key)) { to.add(o); opts.remove(o); return; }
        }

        private void show(int which) {
            opts.clear();
            opts.add(page);
            opts.addAll(which == 0 ? first : which == 1 ? second : which == 2 ? third : fourth);
        }

        private String get(String key) {
            for (Opt o : all) if (o.key.equals(key)) return o.values[o.sel];
            return "";
        }

        private void set(String key, String value) {
            for (Opt o : all) if (o.key.equals(key)) for (int i = 0; i < o.values.length; i++) if (o.values[i].equals(value) && !o.off[i]) o.sel = i;
        }

        /** With FSR on, the mode is the one whose size the row Resolution shows. */
        private void fsrNow() {
            if (fsr.sel == 0) return;
            fsr.sel = FSR_SIZES.length - 1;
            for (int i = 1; i < FSR_SIZES.length - 1; i++) if (FSR_SIZES[i].equals(get("DES_RES_SCALE"))) fsr.sel = i;
        }

        private void presetNow() {
            preset.sel = PRESETS.length;
            for (int p = PRESETS.length - 1; p >= 0; p--) {
                boolean same = true;
                for (int k = 0; k < PRESET_KEYS.length; k++) same &= get(PRESET_KEYS[k]).equals(PRESETS[p][k]);
                if (same) preset.sel = p;
            }
        }

        /** The two switches as the system has them now. */
        private void system() {
            battery.sel = Background.free(getContext()) ? 1 : 0;
            background.sel = Background.limited(getContext()) ? 0 : 1;
        }

        /** Back from the system's question or page. */
        @Override
        public void onWindowFocusChanged(boolean has) {
            super.onWindowFocusChanged(has);
            if (has) { system(); invalidate(); }
        }

        private void moveGame(int i) {
            if (moving != null || i == storage.sel) { asked = -1; invalidate(); return; }
            if (asked != i) { asked = i; moveError = null; invalidate(); return; }
            asked = -1;
            moving = "Moving the game files ...";
            final File phone = GameStorage.phone(getContext()), from = i == 1 ? phone : card, to = i == 1 ? card : phone;
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            new Thread(() -> {
                String err = null;
                final long[] shown = { -1 };
                try {
                    GameStorage.move(from, to, (done, total) -> {
                        final long pct = total == 0 ? 100 : done * 100 / total;
                        if (pct == shown[0]) return;
                        shown[0] = pct;
                        moving = "Moving the game files: " + pct + "% (" + GameStorage.mb(done) + " of " + GameStorage.mb(total)
                                + " MB). Keep the app open.";
                        postInvalidate();
                    });
                } catch (Exception e) { err = "The files were not moved: " + e.getMessage(); }
                final String error = err;
                runOnUiThread(() -> {
                    moving = null;
                    moveError = error;
                    if (error == null) storage.sel = i;
                    getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                    invalidate();
                });
            }, "game-move").start();
            invalidate();
        }

        private void step(Opt o, int d) {
            int i = o.sel + d;
            if (o.driver != null) {       // left and right only go to a button, A presses it
                while (i >= 0 && i < o.labels.length && o.off[i]) i += d;
                if (i >= 0 && i < o.labels.length) o.sel = i;
                invalidate();
                return;
            }
            while (i >= 0 && i < o.labels.length && o.off[i]) i += d;
            if (o == storage && (i < 0 || i >= o.labels.length)) i = o.sel;
            choose(o, i);
        }

        private void go() {
            if (needAccess) {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
                return;
            }
            if (!haveGame || !haveLib || moving != null || loading != null) return;
            save();
            play();
        }

        @Override
        public boolean onKeyDown(int code, KeyEvent e) {
            final int n = opts.size();
            switch (code) {
                case KeyEvent.KEYCODE_DPAD_UP:    focus = Math.max(0, focus - 1); invalidate(); return true;
                case KeyEvent.KEYCODE_DPAD_DOWN:  focus = Math.min(n, focus + 1); invalidate(); return true;
                case KeyEvent.KEYCODE_DPAD_LEFT:  if (focus < n) step(opts.get(focus), -1); return true;
                case KeyEvent.KEYCODE_DPAD_RIGHT: if (focus < n) step(opts.get(focus), 1); return true;
                case KeyEvent.KEYCODE_BUTTON_START: go(); return true;
                case KeyEvent.KEYCODE_BUTTON_A:
                case KeyEvent.KEYCODE_DPAD_CENTER:
                case KeyEvent.KEYCODE_ENTER:
                case KeyEvent.KEYCODE_NUMPAD_ENTER:
                case KeyEvent.KEYCODE_SPACE:
                    if (e.getRepeatCount() > 0) return true;
                    if (focus == n) go();
                    else if (opts.get(focus).driver != null) choose(opts.get(focus), opts.get(focus).sel);
                    else { Opt o = opts.get(focus); int i = o.sel; do { i = (i + 1) % o.labels.length; } while (o.off[i] && i != o.sel); choose(o, i); }
                    return true;
                default: return super.onKeyDown(code, e);
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (e.getActionMasked() != MotionEvent.ACTION_UP) return true;
            final float x = e.getX(), y = e.getY();
            if (playBtn.contains(x, y)) { focus = opts.size(); go(); return true; }
            for (int r = 0; r < opts.size(); r++) {
                Opt o = opts.get(r);
                for (int i = 0; i < o.chip.length; i++)
                    if (o.chip[i].contains(x, y)) { focus = r; choose(o, i); return true; }
            }
            return true;
        }

        private void text(Canvas c, String s, float x, float y, float size, int color, Typeface tf, float spacing) {
            p.setShader(null); p.setStyle(Paint.Style.FILL); p.setTypeface(tf); p.setTextSize(size);
            p.setColor(color); p.setLetterSpacing(spacing); p.setTextAlign(Paint.Align.LEFT);
            c.drawText(s, x, y, p);
        }

        /** Words wrapped to a width; returns the y after the last line. */
        private float para(Canvas c, String s, float x, float y, float w, float size, int color) {
            p.setTypeface(sans); p.setTextSize(size); p.setLetterSpacing(0f);
            StringBuilder line = new StringBuilder();
            for (String word : s.split(" ")) {
                String t = line.length() == 0 ? word : line + " " + word;
                if (p.measureText(t) > w && line.length() > 0) {
                    text(c, line.toString(), x, y, size, color, sans, 0f);
                    y += size * 1.35f;
                    line = new StringBuilder(word);
                } else line = new StringBuilder(t);
            }
            if (line.length() > 0) { text(c, line.toString(), x, y, size, color, sans, 0f); y += size * 1.35f; }
            return y;
        }

        @Override
        protected void onDraw(Canvas c) {
            final float W = getWidth(), H = getHeight();
            u = H / 20f;
            c.drawColor(BG);
            if (art != null) {   // the disc's picture, cropped to fill, under a wash that keeps the text readable
                float s = Math.max(W / art.getWidth(), H / art.getHeight());
                float bw = art.getWidth() * s, bh = art.getHeight() * s;
                p.setShader(null); p.setAlpha(255); p.setFilterBitmap(true);
                c.drawBitmap(art, null, new RectF((W - bw) / 2, (H - bh) / 2, (W + bw) / 2, (H + bh) / 2), p);
                p.setShader(new LinearGradient(0, 0, W, 0, new int[] { 0xE60A0B0D, 0xA60A0B0D, 0xF70A0B0D },
                        new float[] { 0f, 0.26f, 0.44f }, Shader.TileMode.CLAMP));
                p.setStyle(Paint.Style.FILL);
                c.drawRect(0, 0, W, H, p);
                p.setShader(null);
            }

            // Left: the name, what state the files are in, Play.
            final float lx = 1.6f * u;
            final float colW = W * 0.44f - lx - 1.4f * u;       // the left column: everything here fits in it
            float ts = 1.55f * u;
            p.setTypeface(serif); p.setLetterSpacing(0.14f); p.setTextSize(ts);
            final float tw = p.measureText("DEMON'S SOULS");
            if (tw > colW) ts *= colW / tw;
            text(c, "DEMON'S SOULS", lx, 3.4f * u, ts, INK, serif, 0.14f);
            text(c, "ps3recomp for Android", lx, 4.5f * u, 0.62f * u, DIM, sans, 0.06f);
            float y = 6.6f * u;
            if (needAccess)
                y = para(c, "This app holds no game. Build it from your own disc with termux_build.sh in Termux, then "
                        + "allow this app file access so it can read the result.", lx, y, colW, 0.66f * u, WARN);
            else if (!GameLibrary.isBundled(getContext()) && (!haveGame || !haveLib))
                y = para(c, "The game is not built on this device yet. Run termux_build.sh in Termux with your own "
                        + "disc image, then open this app again.", lx, y, colW, 0.66f * u, WARN);
            else if (!haveGame)
                y = para(c, "The game files are not on this device yet. On the computer that built the app, run "
                        + "android/push_game.sh with this device connected.", lx, y, colW, 0.66f * u, WARN);
            if (driverFailed != null)
                y = para(c, Drivers.name(getContext(), driverFailed) + " gave no picture last time. The phone's own driver is chosen again.",
                        lx, y, colW, 0.6f * u, WARN);
            if (!overridden.isEmpty())
                para(c, "des.ini on this device sets " + String.join(", ", overridden)
                        + " itself: its values win over the choices here.", lx, y, colW, 0.6f * u, WARN);

            final boolean pf = focus == opts.size();
            final boolean can = needAccess || (haveGame && haveLib);
            playBtn.set(lx, H - 5.0f * u, lx + 7.4f * u, H - 2.6f * u);
            p.setStyle(Paint.Style.FILL); p.setColor(!can ? 0xFF1A1A1C : pf ? GOLD : 0xFF1D1B17);
            c.drawRoundRect(playBtn, 0.18f * u, 0.18f * u, p);
            p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(Math.max(2f, u * 0.05f)); p.setColor(can ? GOLD : LINE);
            c.drawRoundRect(playBtn, 0.18f * u, 0.18f * u, p);
            p.setStyle(Paint.Style.FILL); p.setTypeface(serif); p.setTextSize(1.05f * u); p.setLetterSpacing(0.2f);
            p.setTextAlign(Paint.Align.CENTER); p.setColor(!can ? DIM : pf ? BG : GOLD);
            if (needAccess) p.setTextSize(0.72f * u);
            c.drawText(needAccess ? "ALLOW ACCESS" : "PLAY", playBtn.centerX(), playBtn.centerY() + 0.36f * u, p);
            text(c, "Start plays from anywhere", lx, H - 1.5f * u, 0.52f * u, DIM, sans, 0.02f);

            // Right: the settings, one row each; the focused one is marked and explained underneath.
            final float rx = W * 0.44f, rw = W - rx - 1.6f * u;
            final float rowH = Math.min(1.75f, 13.2f / opts.size()) * u, top = 1.6f * u, labelW = 6.0f * u;
            final float chipH = Math.min(1.4f * u, rowH - 0.14f * u);     // many rows: lower chips, never overlapping ones
            for (int r = 0; r < opts.size(); r++) {
                Opt o = opts.get(r);
                final float ry = top + r * rowH;
                final boolean f = focus == r;
                if (f) { p.setStyle(Paint.Style.FILL); p.setColor(GOLD); c.drawRect(rx - 0.5f * u, ry + 0.2f * u, rx - 0.38f * u, ry + 0.1f * u + chipH, p); }
                text(c, o.title, rx, ry + 0.15f * u + 0.5f * chipH + 0.25f * u, 0.74f * u, f ? INK : DIM, sans, 0.02f);
                final float cw = (rw - labelW) / Math.max(3, o.labels.length) - 0.3f * u;
                for (int i = 0; i < o.labels.length; i++) {
                    RectF b = o.chip[i];
                    b.set(rx + labelW + i * (cw + 0.3f * u), ry + 0.15f * u, rx + labelW + i * (cw + 0.3f * u) + cw, ry + 0.15f * u + chipH);
                    final boolean on = o.driver == null ? o.sel == i : o.labels[i].equals("In use") || (f && o.sel == i);
                    p.setStyle(Paint.Style.FILL); p.setColor(on ? (f ? GOLD : 0xFF4A4334) : 0x66101012);
                    c.drawRoundRect(b, 0.14f * u, 0.14f * u, p);
                    p.setStyle(Paint.Style.STROKE); p.setStrokeWidth(Math.max(1.5f, u * 0.035f)); p.setColor(on ? GOLD : LINE);
                    c.drawRoundRect(b, 0.14f * u, 0.14f * u, p);
                    p.setStyle(Paint.Style.FILL); p.setTypeface(sans); p.setTextSize(0.68f * u); p.setLetterSpacing(0.02f);
                    p.setTextAlign(Paint.Align.CENTER);
                    final float textW = p.measureText(o.labels[i]);
                    if (textW > cw - 0.2f * u) p.setTextSize(0.68f * u * (cw - 0.2f * u) / textW);
                    p.setColor(o.off[i] ? 0xFF55524B : on ? (f ? BG : INK) : DIM);
                    c.drawText(o.labels[i], b.centerX(), b.centerY() + 0.24f * u, p);
                }
            }
            final float hy = top + opts.size() * rowH + 0.5f * u;
            p.setStyle(Paint.Style.FILL); p.setColor(LINE);
            c.drawRect(rx, hy - 0.55f * u, rx + rw, hy - 0.55f * u + Math.max(1f, u * 0.03f), p);
            if (focus < opts.size()) {
                Opt o = opts.get(focus);
                String hint = o.hints[o.sel];
                int color = INK;
                if (page.sel == 3) {
                    if (loading != null) hint = loading;
                    else if (driverNote != null) { hint = driverNote; if (driverBad) color = WARN; }
                    else if (looking) hint = "Looking for drivers on GitHub ...";
                }
                if (o == storage) {
                    if (moving != null) hint = moving;
                    else if (asked >= 0) { hint = "Move the game files to the " + (asked == 1 ? "SD card" : "phone") + "? Tap it again to start. It takes some minutes; your saves stay where they are."; color = GOLD; }
                    else if (moveError != null) { hint = moveError; color = WARN; }
                }
                para(c, hint, rx, hy + 0.5f * u, rw, 0.62f * u, color);
            } else {
                StringBuilder s = new StringBuilder();
                for (Opt o : opts) { if (o.driver != null) continue; if (s.length() > 0) s.append("  ·  "); s.append(o.title).append(": ").append(o.labels[o.sel]); }
                para(c, s.toString(), rx, hy + 0.5f * u, rw, 0.58f * u, DIM);
            }
        }
    }
}
