package io.github.timboat.desrecomp;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * On-screen controls over the game: a floating movement stick (RunStick: pull past the ring to run), the camera by
 * dragging anywhere on the right half, and the buttons. The state goes to the game's pad port 0 through
 * nativeTouchPad (android_main.cpp -> cellPad.c's ps3_pad_touch_set), merged with a real controller or keyboard.
 * Hidden while a game controller is connected.
 *
 * The game's own menus take the finger: a tap on an item chooses it, a drag up or down scrolls. With the Start menu and
 * what it opens one can still walk, so the controls stay, and an item under a finger comes before a button there. In
 * the other menus whose items can be tapped only back (circle) and the tabs (L1, R1) are left on the screen.
 *
 * The small "EDIT" button at the top opens the layout editor: drag a button to move it, the edge handles set the stick's
 * zone, the bar at the top sizes the chosen control, sets the opacity and camera speed, and resets, cancels or saves.
 */
public class TouchControls extends View implements InputManager.InputDeviceListener {
    static native void nativeTouchPad(int buttons, int sticks);
    /** what: 0 the menu's state (1 open, 2 one can walk, 4 items can be tapped), 1 a tap, 2 x notches of scrolling, 3 an item there? */
    static native int nativeMenu(int what, float x, float y, int w, int h);

    private int menu(int what, float x, float y) {
        try { return nativeMenu(what, x, y, getWidth(), getHeight()); } catch (UnsatisfiedLinkError e) { return 0; }
    }

    private boolean menuOpen, bare;      // bare: a menu is all there is, the controls are put away
    private int menuPointer = -1, bareVotes;
    private float menuX, menuY, menuFrom;
    private boolean menuMoved, title;       // title: PRESS START, where a finger anywhere will do
    private final Runnable watch = new Runnable() {
        @Override public void run() {
            final int s = menu(0, 0, 0);
            menuOpen = (s & 1) != 0; title = (s & 8) != 0;
            final boolean want = (s & 7) == 5;
            // a menu that opens or closes is without a state for some steps: only what stays is followed
            bareVotes = want == bare ? 0 : bareVotes + 1;
            if (bareVotes >= 3 && !editing) {
                bare = want; bareVotes = 0;
                letGoOfAll(); send(); invalidate();
            }
            ui.postDelayed(this, 80);
        }
    };
    @Override protected void onAttachedToWindow() { super.onAttachedToWindow(); ui.removeCallbacks(watch); ui.post(watch); }
    @Override protected void onDetachedFromWindow() { ui.removeCallbacks(watch); super.onDetachedFromWindow(); }

    private boolean shown(Btn b) { return editing || !bare || b.mask == CIRCLE || b.mask == L1 || b.mask == R1; }

    // CELL_PAD_CTRL_* (libs/input/cellPad.h)
    static final int SELECT = 1, L3 = 1 << 1, R3 = 1 << 2, START = 1 << 3, UP = 1 << 4, RIGHT = 1 << 5,
            DOWN = 1 << 6, LEFT = 1 << 7, L2 = 1 << 8, R2 = 1 << 9, L1 = 1 << 10, R1 = 1 << 11,
            TRIANGLE = 1 << 12, CIRCLE = 1 << 13, CROSS = 1 << 14, SQUARE = 1 << 15;

    static final class Btn {
        final int mask; final String key, label; final boolean round;
        final RectF r = new RectF();
        float cx, cy, w, h;       // the default place and size, in pixels
        float fx = -1, fy = -1;   // the player's place, as fractions of the screen; -1 = the default
        float scale = 1f;
        int pointer = -1;
        Btn(int mask, String key, String label, boolean round) { this.mask = mask; this.key = key; this.label = label; this.round = round; }
    }

    private static final float ZONE_W = 0.42f, ZONE_TOP = 0.35f;
    private static final int LINE = 0xFFC9A961, INK = 0xFFD9D3C5;

    private final List<Btn> btns = new ArrayList<>();
    private final RunStick ls = new RunStick();
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Runnable later = this::send;
    private final SharedPreferences prefs;
    private final InputManager im;
    private float u = 100;        // a tenth of the height, in pixels
    private int sentButtons = 0, sentSticks = 0x80808080;

    private float zoneW = ZONE_W, zoneTop = ZONE_TOP, stickScale = 1f, opacity = 1f, camSpeed = 1f;
    private boolean runOn = true;

    // the camera: a drag's speed as the right stick's tilt
    private int camPointer = -1;
    private float camX, camY, camVx, camVy;
    private long camT;

    // the editor
    private static final String[] TOOLS = { "−", "+", "OPACITY", "CAMERA", "RUN", "RESET", "CANCEL", "DONE" };
    private final RectF gear = new RectF();
    private final RectF[] tools = new RectF[TOOLS.length];
    private boolean editing;
    private Btn chosen;           // null = the stick
    private int editPointer = -1, editWhat;   // 1 a button, 2 the zone's right edge, 3 its top edge
    private float grabDx, grabDy;
    private boolean gearDown;

    public TouchControls(Context ctx) {
        super(ctx);
        setFocusable(false);      // keys stay with SDL's surface
        setFocusableInTouchMode(false);
        prefs = ctx.getSharedPreferences("touch_layout", Context.MODE_PRIVATE);
        btns.add(new Btn(CROSS, "cross", "✕", true));
        btns.add(new Btn(CIRCLE, "circle", "○", true));
        btns.add(new Btn(SQUARE, "square", "□", true));
        btns.add(new Btn(TRIANGLE, "triangle", "△", true));
        btns.add(new Btn(R1, "r1", "R1", true));
        btns.add(new Btn(R2, "r2", "R2", true));
        btns.add(new Btn(L1, "l1", "L1", true));
        btns.add(new Btn(L2, "l2", "L2", true));
        btns.add(new Btn(R3, "r3", "LOCK", true));
        btns.add(new Btn(L3, "l3", "L3", true));
        btns.add(new Btn(UP, "up", "▲", true));
        btns.add(new Btn(DOWN, "down", "▼", true));
        btns.add(new Btn(LEFT, "left", "◀", true));
        btns.add(new Btn(RIGHT, "right", "▶", true));
        btns.add(new Btn(SELECT, "select", "SELECT", false));
        btns.add(new Btn(START, "start", "START", false));
        for (int i = 0; i < tools.length; i++) tools[i] = new RectF();
        line.setStyle(Paint.Style.STROKE);
        text.setTextAlign(Paint.Align.CENTER);
        load();
        im = (InputManager) ctx.getSystemService(Context.INPUT_SERVICE);
        if (im != null) im.registerInputDeviceListener(this, ui);
        updateVisibility();
    }

    // ---- the layout ----

    private static float clamp(float v, float lo, float hi) { return v >= lo ? Math.min(v, hi) : lo; }   // NaN -> lo

    private void load() {
        zoneW = clamp(prefs.getFloat("zone_w", ZONE_W), 0.15f, 0.48f);
        zoneTop = clamp(prefs.getFloat("zone_top", ZONE_TOP), 0.05f, 0.7f);
        stickScale = clamp(prefs.getFloat("stick", 1f), 0.5f, 1.8f);
        opacity = clamp(prefs.getFloat("opacity", 1f), 0.25f, 1.75f);
        camSpeed = clamp(prefs.getFloat("camera", 1f), 0.5f, 2.5f);
        runOn = prefs.getBoolean("run", true);
        for (Btn b : btns) {
            b.fx = prefs.getFloat(b.key + "_x", -1f);
            b.fy = prefs.getFloat(b.key + "_y", -1f);
            b.scale = clamp(prefs.getFloat(b.key + "_s", 1f), 0.6f, 2f);
        }
    }

    private void store() {
        SharedPreferences.Editor e = prefs.edit().clear().putFloat("zone_w", zoneW).putFloat("zone_top", zoneTop)
                .putFloat("stick", stickScale).putFloat("opacity", opacity).putFloat("camera", camSpeed).putBoolean("run", runOn);
        for (Btn b : btns) {
            if (b.fx >= 0) e.putFloat(b.key + "_x", b.fx).putFloat(b.key + "_y", b.fy);
            if (b.scale != 1f) e.putFloat(b.key + "_s", b.scale);
        }
        e.apply();
    }

    private void defaults() {
        zoneW = ZONE_W; zoneTop = ZONE_TOP; stickScale = opacity = camSpeed = 1f; runOn = true;
        for (Btn b : btns) { b.fx = b.fy = -1; b.scale = 1f; }
        layoutButtons();
    }

    private void place(int mask, float cx, float cy, float w, float h) {
        for (Btn b : btns) if (b.mask == mask) { b.cx = cx; b.cy = cy; b.w = w; b.h = h; }
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        u = h / 10f;
        final float d = 1.35f * u;
        // attacks under the thumb, dodge and use around them, the guard hand on the top left
        place(R1, w - 1.7f * u, h - 3.6f * u, 1.75f * u, 1.75f * u);
        place(R2, w - 1.5f * u, h - 5.6f * u, d, d);
        place(CIRCLE, w - 3.5f * u, h - 2.5f * u, 1.5f * u, 1.5f * u);
        place(CROSS, w - 1.9f * u, h - 1.3f * u, d, d);
        place(SQUARE, w - 3.6f * u, h - 4.4f * u, d, d);
        place(TRIANGLE, w - 5.2f * u, h - 1.2f * u, d, d);
        place(R3, w - 3.3f * u, h - 6.2f * u, 1.2f * u, 1.2f * u);
        place(L1, 1.3f * u, 2.6f * u, 1.5f * u, 1.5f * u);
        place(L2, 3.0f * u, 2.2f * u, d, d);
        place(L3, 4.5f * u, 2.2f * u, 1.0f * u, 1.0f * u);
        final float dx = w - 2.3f * u, dy = 1.95f * u, db = 0.95f * u, dr = 0.95f * u;
        place(UP, dx, dy - db, dr, dr);
        place(DOWN, dx, dy + db, dr, dr);
        place(LEFT, dx - db, dy, dr, dr);
        place(RIGHT, dx + db, dy, dr, dr);
        place(SELECT, w / 2f - 1.7f * u, 0.6f * u, 1.7f * u, 0.75f * u);
        place(START, w / 2f + 1.7f * u, 0.6f * u, 1.7f * u, 0.75f * u);
        gear.set(w / 2f - 0.55f * u, 0.22f * u, w / 2f + 0.55f * u, 0.98f * u);
        final float tw = Math.min(1.75f * u, (w - 0.6f * u) / TOOLS.length), x0 = (w - tw * TOOLS.length) / 2f;
        for (int i = 0; i < tools.length; i++)
            tools[i].set(x0 + i * tw + 0.05f * u, 0.15f * u, x0 + (i + 1) * tw - 0.05f * u, 1.1f * u);
        line.setStrokeWidth(Math.max(2f, 0.04f * u));
        layoutButtons();
    }

    private void layoutButtons() {
        for (Btn b : btns) {
            final float hw = b.w * b.scale / 2f, hh = b.h * b.scale / 2f;
            final float cx = clamp(b.fx >= 0 ? b.fx * getWidth() : b.cx, hw, Math.max(hw, getWidth() - hw));
            final float cy = clamp(b.fy >= 0 ? b.fy * getHeight() : b.cy, hh, Math.max(hh, getHeight() - hh));
            b.r.set(cx - hw, cy - hh, cx + hw, cy + hh);
        }
    }

    private float stickR() { return 1.3f * u * stickScale; }

    private Btn hit(float x, float y) {
        final float slack = 0.12f * u;
        Btn best = null;
        float bestD = Float.MAX_VALUE;
        for (Btn b : btns) {
            if (!shown(b)) continue;
            if (x < b.r.left - slack || x > b.r.right + slack || y < b.r.top - slack || y > b.r.bottom + slack) continue;
            final float d = (float) Math.hypot(x - b.r.centerX(), y - b.r.centerY()) / b.r.width();
            if (d < bestD) { bestD = d; best = b; }
        }
        return best;
    }

    // ---- playing ----

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (editing) return editTouch(e);
        final int idx = e.getActionIndex();
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                final int id = e.getPointerId(idx);
                final float x = e.getX(idx), y = e.getY(idx);
                if (!bare && gear.contains(x, y)) { gearDown = true; break; }
                if (menuOpen && menuPointer < 0 && (menu(3, x, y) != 0 || ((bare || title) && hit(x, y) == null))) {
                    menuPointer = id; menuX = x; menuY = menuFrom = y; menuMoved = false;
                    break;
                }
                if (bare && hit(x, y) == null) break;
                final Btn b = hit(x, y);
                if (b != null && b.pointer < 0) {
                    b.pointer = id;
                    if (x >= getWidth() * 0.5f && camPointer < 0) camStart(id, x, y, e.getEventTime());   // aim while attacking
                } else if (x < zoneW * getWidth() && y > zoneTop * getHeight()) {
                    if (ls.pointer < 0) ls.grab(id, x, y);
                } else if (x >= zoneW * getWidth()) {
                    if (camPointer < 0 || buttonHolds(camPointer)) camStart(id, x, y, e.getEventTime());
                }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < e.getPointerCount(); i++) {
                    final int id = e.getPointerId(i);
                    if (menuPointer == id) {
                        if (Math.hypot(e.getX(i) - menuX, e.getY(i) - menuY) > 0.35f * u) menuMoved = true;
                        final int rows = (int) ((e.getY(i) - menuFrom) / (0.55f * u));      // the finger up: further down the list
                        if (menuMoved && rows != 0) { menu(2, rows, 0); menuFrom += rows * 0.55f * u; }
                    }
                    if (ls.pointer == id) ls.drag(e.getX(i), e.getY(i), stickR(), runOn, now());
                    if (camPointer == id) camMove(e.getX(i), e.getY(i), e.getEventTime());
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP: {
                final int id = e.getPointerId(idx);
                if (gearDown && gear.contains(e.getX(idx), e.getY(idx))) { gearDown = false; openEditor(); return true; }
                gearDown = false;
                if (menuPointer == id) {
                    if (!menuMoved) menu(1, menuX, menuY);
                    menuPointer = -1;
                }
                for (Btn b : btns) if (b.pointer == id) b.pointer = -1;
                if (ls.pointer == id) ls.release(now());
                if (camPointer == id) camStop();
                break;
            }
            case MotionEvent.ACTION_CANCEL:
                letGoOfAll();
                break;
            default:
                return true;
        }
        send();
        invalidate();
        return true;   // nothing reaches SDL's surface (its touches would be mouse clicks)
    }

    private static long now() { return SystemClock.uptimeMillis(); }

    private boolean buttonHolds(int id) {
        for (Btn b : btns) if (b.pointer == id) return true;
        return false;
    }

    private void camStart(int id, float x, float y, long t) { camPointer = id; camX = x; camY = y; camT = t; camVx = camVy = 0; }
    private void camStop() { camPointer = -1; camVx = camVy = 0; }

    /** The thumb's speed, smoothed over about 40 ms, becomes the tilt: a drag of a third of the height a second is half. */
    private void camMove(float x, float y, long t) {
        final float dt = (t - camT) / 1000f;
        if (dt <= 0) return;
        final float k = Math.min(1f, dt / 0.04f), unit = getHeight() * 0.7f / camSpeed;
        camVx += ((x - camX) / dt / unit - camVx) * k;
        camVy += ((y - camY) / dt / unit - camVy) * k;
        camX = x; camY = y; camT = t;
    }

    /** The game ignores the first part of a stick's travel: any real movement starts past it. */
    private static int tilt(float v) {
        final float a = Math.abs(v);
        if (a < 0.02f) return 128;
        return Math.round(128 + Math.signum(v) * Math.min(1f, 0.28f + 0.72f * a) * 127);
    }

    private void letGoOfAll() {
        for (Btn b : btns) b.pointer = -1;
        ls.cancel();
        camStop();
        menuPointer = -1;
        gearDown = false;
    }

    private void send() {
        ui.removeCallbacks(later);
        final long t = now();
        int m = 0;
        for (Btn b : btns) if (b.pointer >= 0) m |= b.mask;
        m = ls.circle((m & CIRCLE) != 0, t) ? m | CIRCLE : m & ~CIRCLE;
        long wait = ls.nextChange(t);
        if (camPointer >= 0 && (camVx != 0 || camVy != 0)) {      // a thumb held still sends no events: the camera stops
            if (SystemClock.uptimeMillis() - camT > 50) camVx = camVy = 0;
            else wait = wait == 0 ? 25 : Math.min(wait, 25);
        }
        final int sticks = ls.ax | ls.ay << 8 | tilt(camVx) << 16 | tilt(camVy) << 24;
        if (wait > 0) ui.postDelayed(later, wait);
        if (m == sentButtons && sticks == sentSticks) return;
        sentButtons = m; sentSticks = sticks;
        try { nativeTouchPad(m, sticks); } catch (UnsatisfiedLinkError ignored) { }
    }

    // ---- the editor ----

    private void openEditor() {
        letGoOfAll();
        send();
        editing = true;
        chosen = null;
        editPointer = -1;
        invalidate();
    }

    /** The Back key while the editor is open: closes it without saving. */
    boolean closeEditor() {
        if (!editing) return false;
        load();
        layoutButtons();
        editing = false;
        invalidate();
        return true;
    }

    private boolean editTouch(MotionEvent e) {
        final int a = e.getActionMasked();
        final float zx = zoneW * getWidth(), zy = zoneTop * getHeight();
        if (a == MotionEvent.ACTION_DOWN) {
            final float x = e.getX(), y = e.getY();
            for (int i = 0; i < tools.length; i++) if (tools[i].contains(x, y)) { tool(i); return true; }
            editPointer = e.getPointerId(0);
            final Btn b = hit(x, y);
            if (b != null) { chosen = b; editWhat = 1; grabDx = b.r.centerX() - x; grabDy = b.r.centerY() - y; }
            else if (Math.abs(x - zx) < 0.6f * u && y > zy) { chosen = null; editWhat = 2; }
            else if (Math.abs(y - zy) < 0.6f * u && x < zx) { chosen = null; editWhat = 3; }
            else { editWhat = 0; if (x < zx && y > zy) chosen = null; }
        } else if (a == MotionEvent.ACTION_MOVE && editPointer >= 0) {
            final int i = e.findPointerIndex(editPointer);
            if (i < 0) return true;
            final float x = e.getX(i), y = e.getY(i);
            if (editWhat == 1) {
                chosen.fx = clamp((x + grabDx) / getWidth(), 0f, 1f);
                chosen.fy = clamp((y + grabDy) / getHeight(), 0f, 1f);
                layoutButtons();
            } else if (editWhat == 2) zoneW = clamp(x / getWidth(), 0.15f, 0.48f);
            else if (editWhat == 3) zoneTop = clamp(y / getHeight(), 0.05f, 0.7f);
        } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) editPointer = -1;
        invalidate();
        return true;
    }

    private void tool(int i) {
        switch (i) {
            case 0:
            case 1: {
                final float d = i == 0 ? -0.1f : 0.1f;
                if (chosen == null) stickScale = clamp(stickScale + d, 0.5f, 1.8f);
                else { chosen.scale = clamp(chosen.scale + d, 0.6f, 2f); layoutButtons(); }
                break;
            }
            case 2: opacity = opacity >= 1.7f ? 0.25f : opacity + 0.25f; break;
            case 3: camSpeed = camSpeed >= 2.45f ? 0.5f : camSpeed + 0.25f; break;
            case 4: runOn = !runOn; break;
            case 5: defaults(); break;
            case 6: closeEditor(); break;
            default: store(); editing = false;
        }
        invalidate();
    }

    // ---- drawing ----

    private int white(int alpha) { return Math.min(255, Math.round(alpha * (editing ? Math.max(opacity, 0.6f) : opacity))) << 24 | 0xFFFFFF; }

    private void label(Canvas c, String s, RectF r, float size, int color) {
        text.setTextSize(size);
        text.setColor(color);
        final float w = text.measureText(s), room = r.width() * 0.86f;
        if (w > room) text.setTextSize(size * room / w);
        c.drawText(s, r.centerX(), r.centerY() - (text.descent() + text.ascent()) / 2, text);
    }

    @Override
    protected void onDraw(Canvas c) {
        if (editing) {
            c.drawColor(0x70000000);
            fill.setColor(0x24C9A961);
            c.drawRect(0, zoneTop * getHeight(), zoneW * getWidth(), getHeight(), fill);
            line.setColor(LINE);
            c.drawRect(0, zoneTop * getHeight(), zoneW * getWidth(), getHeight(), line);
            fill.setColor(LINE);
            c.drawCircle(zoneW * getWidth(), (zoneTop + 1f) / 2f * getHeight(), 0.25f * u, fill);
            c.drawCircle(zoneW / 2f * getWidth(), zoneTop * getHeight(), 0.25f * u, fill);
        }
        for (Btn b : btns) {
            if (!shown(b)) continue;
            final boolean on = b.pointer >= 0 || (b.mask == CIRCLE && ls.running);
            fill.setColor(white(on ? 0x80 : 0x20));
            line.setColor(editing && chosen == b ? LINE : white(on ? 0xC0 : 0x58));
            if (b.round) { c.drawOval(b.r, fill); c.drawOval(b.r, line); }
            else { final float rr = 0.2f * u; c.drawRoundRect(b.r, rr, rr, fill); c.drawRoundRect(b.r, rr, rr, line); }
            label(c, b.label, b.r, Math.min(0.42f * u, b.r.height() * 0.4f), white(on ? 255 : 170));
        }
        if (bare && !editing) return;
        drawStick(c);
        if (!editing) {
            line.setColor(white(0x40));
            c.drawRoundRect(gear, 0.2f * u, 0.2f * u, line);
            label(c, "EDIT", gear, 0.3f * u, white(0x80));
            return;
        }
        for (int i = 0; i < tools.length; i++) {
            fill.setColor(0xF0101012);
            c.drawRoundRect(tools[i], 0.12f * u, 0.12f * u, fill);
            line.setColor(LINE);
            c.drawRoundRect(tools[i], 0.12f * u, 0.12f * u, line);
            String s = TOOLS[i];
            if (i == 2) s += " " + Math.round(opacity * 100) + "%";
            else if (i == 3) s += " " + String.format(Locale.ROOT, "%.2f", camSpeed);
            else if (i == 4) s += runOn ? " ON" : " OFF";
            label(c, s, tools[i], 0.36f * u, INK);
        }
    }

    private void drawStick(Canvas c) {
        final boolean on = ls.pointer >= 0;
        final float R = stickR();
        final float bx = on ? ls.ox : zoneW / 2f * getWidth(), by = on ? ls.oy : (zoneTop + (1f - zoneTop) * 0.62f) * getHeight();
        fill.setColor(white(on ? 0x28 : 0x10));
        line.setColor(editing && chosen == null ? LINE : white(on ? 0x90 : 0x30));
        c.drawCircle(bx, by, R, fill);
        c.drawCircle(bx, by, R, line);
        fill.setColor(ls.running ? 0xB0C9A961 : white(on ? 0x90 : 0x28));
        // the knob goes with the thumb, but not out of the ring
        final float dx = on ? ls.x - bx : 0f, dy = on ? ls.y - by : 0f, max = R;
        final float k = Math.min(1f, max / Math.max(1f, (float) Math.hypot(dx, dy)));
        c.drawCircle(bx + dx * k, by + dy * k, 0.45f * R, fill);
    }

    // ---- hidden while a real controller is connected ----

    private static boolean isGamepad(InputDevice d) {
        if (d == null || d.isVirtual()) return false;
        int src = d.getSources();
        return (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
               (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private void updateVisibility() {
        boolean pad = false;
        for (int id : InputDevice.getDeviceIds()) if (isGamepad(InputDevice.getDevice(id))) pad = true;
        if (pad) {
            closeEditor();
            letGoOfAll();
            send();
        }
        setVisibility(pad ? GONE : VISIBLE);
    }

    @Override public void onInputDeviceAdded(int id) { updateVisibility(); }
    @Override public void onInputDeviceRemoved(int id) { updateVisibility(); }
    @Override public void onInputDeviceChanged(int id) { updateVisibility(); }
}
