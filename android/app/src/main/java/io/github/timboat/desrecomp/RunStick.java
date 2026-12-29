package io.github.timboat.desrecomp;

/**
 * The floating movement stick (no Android classes: android/tests/RunStickTest.java runs it on a PC). It is centred
 * where the thumb lands. Inside the ring the tilt is walking speed; the thumb pulled well past the ring holds the
 * run button (circle) until it comes back near the ring.
 *
 * In the game a short press of circle is a roll and a held one is a run, so a run is held for at least RUN_MIN_MS
 * even when the thumb goes back sooner. The player's own press of circle while running is played as let go, a short
 * press, let go: a roll, however quick the tap was.
 */
final class RunStick {
    static final float DEAD = 0.10f, RUN_ON = 1.45f, RUN_OFF = 1.15f, FOLLOW = 1.9f;
    static final long RUN_MIN_MS = 450, GAP_MS = 70, TAP_MS = 100, ROLL_MS = GAP_MS + TAP_MS + GAP_MS;

    int pointer = -1;
    float ox, oy, x, y;
    int ax = 128, ay = 128;
    boolean running;
    private long runStart, rollStart = -ROLL_MS;
    private boolean wasPressed;

    void grab(int id, float px, float py) {
        pointer = id;
        ox = x = px;
        oy = y = py;
        ax = ay = 128;
    }

    void drag(float px, float py, float radius, boolean runEnabled, long now) {
        x = px;
        y = py;
        float dx = (px - ox) / radius, dy = (py - oy) / radius;
        final float len = (float) Math.hypot(dx, dy);
        final float follow = runEnabled ? FOLLOW : 1f;
        if (len > follow) {      // the base trails the thumb, so turning round stays quick
            ox = px - dx / len * follow * radius;
            oy = py - dy / len * follow * radius;
        }
        if (len > 1f) { dx /= len; dy /= len; }
        final float tilt = Math.min(1f, len);
        final float out = tilt <= DEAD ? 0f : (tilt - DEAD) / (1f - DEAD) / tilt;
        ax = axis(dx * out);
        ay = axis(dy * out);
        if (!running && runEnabled && len >= RUN_ON) { running = true; runStart = now; }
        else if (running && (len < RUN_OFF || !runEnabled) && now - runStart >= RUN_MIN_MS) running = false;
    }

    void release(long now) {
        pointer = -1;
        ax = ay = 128;
        if (running && now - runStart >= RUN_MIN_MS) running = false;
    }

    void cancel() {
        pointer = -1;
        ax = ay = 128;
        running = false;
        rollStart = -ROLL_MS;
    }

    /** Whether circle is down now: the player's own press, or the run. */
    boolean circle(boolean pressed, long now) {
        if (pressed && !wasPressed && running) rollStart = now;
        wasPressed = pressed;
        final long r = now - rollStart;
        if (r < ROLL_MS) return r >= GAP_MS && r < GAP_MS + TAP_MS;
        if (running && pointer < 0 && now - runStart >= RUN_MIN_MS) running = false;
        return pressed || running;
    }

    /** Milliseconds until circle() can change by itself; 0 = never. */
    long nextChange(long now) {
        final long r = now - rollStart;
        if (r < ROLL_MS) return (r < GAP_MS ? GAP_MS : r < GAP_MS + TAP_MS ? GAP_MS + TAP_MS : ROLL_MS) - r;
        if (running && pointer < 0) return Math.max(1, runStart + RUN_MIN_MS - now);
        return 0;
    }

    private static int axis(float v) { return Math.max(0, Math.min(255, Math.round(128 + v * 127))); }
}
