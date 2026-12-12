package com.generalsx.zerohour;

import android.app.Activity;
import android.content.Context;
import android.os.Build;
import android.os.PowerManager;
import android.util.Log;

/**
 * The game process's side of the power settings, set up before the engine starts.
 *
 * GeneralsX @feature Claude 12/12/2026 Two system features that only the game's own window and
 * process can use:
 *
 *  - The system game dashboard (Samsung Game Booster, Android's Game Dashboard) lets a player pick
 *    Performance or Battery for this game. res/xml/game_mode_config.xml declares that the game
 *    handles both itself, so the system leaves our frame rate and resolution alone instead of
 *    downscaling the surface under the engine. The choice is handed to the engine through
 *    GX_SYSTEM_POWER_MODE, which takes precedence over the launcher's GXPowerMode for the session
 *    (SDL3GameEngine::init, gles_perf_policy.h).
 *
 *  - Sustained performance mode, on devices that offer it, holds the clocks at a level the device
 *    can keep for hours instead of boosting and then throttling. That trades a little peak speed
 *    for steady frames -- the right trade for a long battle, but not what someone who picked
 *    Performance asked for, so it is left off in that mode.
 */
final class GamePerformanceSession {
    private static final String TAG = "GeneralsZH";

    private GamePerformanceSession() {}

    /** Call before super.onCreate(): the engine reads the environment as it starts. */
    static String prepare(Context ctx) {
        int systemMode = DeviceProfile.systemGameMode(ctx);
        String launcherMode = DeviceProfile.readPowerMode();
        String effective = DeviceProfile.effectivePowerMode(systemMode, launcherMode);
        try {
            if (systemMode == 2 || systemMode == 3) {
                android.system.Os.setenv("GX_SYSTEM_POWER_MODE", effective, true);
            } else {
                android.system.Os.unsetenv("GX_SYSTEM_POWER_MODE");
            }
        } catch (android.system.ErrnoException e) {
            Log.w(TAG, "could not pass the system game mode to the engine", e);
        }
        Log.i(TAG, "power mode: " + effective + " (launcher " + launcherMode + ", system game mode " + systemMode + ")");
        return effective;
    }

    /** Call once the window exists (after super.onCreate()). */
    static void applyToWindow(Activity activity, String effectiveMode) {
        if (Build.VERSION.SDK_INT < 24) return;
        PowerManager pm = (PowerManager) activity.getSystemService(Context.POWER_SERVICE);
        boolean supported = pm != null && pm.isSustainedPerformanceModeSupported();
        boolean wanted = supported && !DeviceProfile.POWER_PERFORMANCE.equals(effectiveMode);
        activity.getWindow().setSustainedPerformanceMode(wanted);
        Log.i(TAG, "sustained performance mode: " + (supported ? (wanted ? "on" : "off (performance mode)") : "not supported"));
    }
}
