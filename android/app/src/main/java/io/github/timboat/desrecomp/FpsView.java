package io.github.timboat.desrecomp;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.SystemClock;
import android.view.View;

import java.util.Locale;

/** The game's frames a second in the top left corner (first screen, "FPS counter"; DES_SHOW_FPS=0: none). */
final class FpsView extends View {
    /** Frames the game has shown so far; -1 = no counter wanted. android_main.cpp */
    private static native long frames();

    private static final long EVERY_MS = 500;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private long lastFrames = -1, lastTime;
    private String text = "";

    FpsView(Context c) {
        super(c);
        paint.setTextSize(14f * c.getResources().getDisplayMetrics().density);
        paint.setColor(0xFFF0E6C8);
        paint.setShadowLayer(4f, 0f, 1f, 0xFF000000);
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        postDelayed(this::tick, EVERY_MS);
    }

    private void tick() {
        final long n;
        try { n = frames(); } catch (UnsatisfiedLinkError e) { return; }   // a game library older than this app
        if (n < 0) { setVisibility(GONE); return; }
        final long now = SystemClock.uptimeMillis();
        if (lastFrames >= 0 && now > lastTime) {
            final String t = String.format(Locale.ROOT, "%.0f FPS", (n - lastFrames) * 1000.0 / (now - lastTime));
            if (!t.equals(text)) { text = t; invalidate(); }
        }
        lastFrames = n;
        lastTime = now;
        if (isAttachedToWindow()) postDelayed(this::tick, EVERY_MS);
    }

    @Override
    protected void onDraw(Canvas c) { c.drawText(text, paint.getTextSize() * 0.6f, paint.getTextSize() * 1.3f, paint); }
}
