package io.github.timboat.desrecomp;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.PowerManager;
import android.provider.Settings;

/**
 * What the phone does to the game while it is not on the screen: battery saving (Doze, app standby) and the limit on
 * background work. An app cannot change either by itself: the system asks the player, or its own page has the switch.
 */
final class Background {
    private Background() {}

    /** Battery saving leaves the game alone. */
    static boolean free(Context c) {
        PowerManager p = (PowerManager) c.getSystemService(Context.POWER_SERVICE);
        return p != null && p.isIgnoringBatteryOptimizations(c.getPackageName());
    }

    /** The player or the phone has limited the game's background work. */
    static boolean limited(Context c) {
        ActivityManager a = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        return Build.VERSION.SDK_INT >= 28 && a != null && a.isBackgroundRestricted();
    }

    static void askFree(Activity a) {
        if (!open(a, new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, self(a)))) listOfApps(a);
    }

    /** The system's list, where the exemption can be taken back. */
    static void listOfApps(Activity a) {
        if (!open(a, new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))) appPage(a);
    }

    /** The app's own page in the settings: Battery has the switch for background work. */
    static void appPage(Activity a) { open(a, new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, self(a))); }

    private static Uri self(Context c) { return Uri.parse("package:" + c.getPackageName()); }

    private static boolean open(Activity a, Intent i) {
        try { a.startActivity(i); return true; } catch (ActivityNotFoundException | SecurityException e) { return false; }
    }
}
