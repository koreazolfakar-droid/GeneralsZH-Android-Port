package com.generalsx.zerohour;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;
import android.os.Build;
import android.os.PowerManager;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.Locale;

/**
 * What this device is, how hard the game should push it, and how it is doing right now.
 *
 * GeneralsX @feature Claude 12/12/2026 The launcher asked every player to tune the upscaler and
 * the frame budget by trial and error, with nothing to go on. This reads the hardware once (RAM,
 * cores, the fastest core's clock, the media performance class, the GPU's own name, the screen's
 * pixel count), places it in one of three tiers, and proposes the settings that fit that tier.
 *
 * It proposes only what is safe to change for anyone: the power mode, the scene's render scale and
 * the dynamic resolution. It never touches the render backend or the simulation rate. The backend
 * is a driver question this port deliberately leaves to the player (see
 * SetupActivity.getRenderBackendChoice), and the simulation rate decides who can play together.
 * Nothing is applied until the player presses the button that applies it.
 *
 * classify() and recommend() are pure, so scripts/qa/test-launcher-performance.py runs them on a
 * host.
 */
final class DeviceProfile {
    private DeviceProfile() {}

    enum Tier { LOW, MID, HIGH }

    // Index into SetupActivity's UPSCALE_MODES: off, ultra (77%), quality (67%), balanced (59%).
    static final int UPSCALE_OFF = 0;
    static final int UPSCALE_ULTRA = 1;
    static final int UPSCALE_QUALITY = 2;

    static final String POWER_PERFORMANCE = "performance";
    static final String POWER_BALANCED = "balanced";
    static final String POWER_BATTERY = "battery";

    static final class Hardware {
        final long ramMb;
        final int cores;
        final int maxFreqMhz;      // 0 = unknown
        final int performanceClass; // 0 = not declared by the device
        final String soc;
        final String gpu;          // empty when the driver would not say
        final int screenW, screenH;

        Hardware(long ramMb, int cores, int maxFreqMhz, int performanceClass,
                 String soc, String gpu, int screenW, int screenH) {
            this.ramMb = ramMb;
            this.cores = cores;
            this.maxFreqMhz = maxFreqMhz;
            this.performanceClass = performanceClass;
            this.soc = soc == null ? "" : soc;
            this.gpu = gpu == null ? "" : gpu;
            this.screenW = screenW;
            this.screenH = screenH;
        }

        long pixels() {
            return (long) screenW * screenH;
        }
    }

    static final class Recommendation {
        final Tier tier;
        final String powerMode;
        final int upscaleIndex;
        final boolean dynamicResolution;

        Recommendation(Tier tier, String powerMode, int upscaleIndex, boolean dynamicResolution) {
            this.tier = tier;
            this.powerMode = powerMode;
            this.upscaleIndex = upscaleIndex;
            this.dynamicResolution = dynamicResolution;
        }
    }

    /** A point score per signal; unknown signals score nothing rather than guessing. */
    static Tier classify(long ramMb, int cores, int maxFreqMhz, int performanceClass, String gpu) {
        int score = 0;
        if (ramMb >= 7500) score += 2;
        else if (ramMb >= 5500) score += 1;
        else if (ramMb > 0 && ramMb < 3500) score -= 2;

        if (maxFreqMhz >= 2800) score += 2;
        else if (maxFreqMhz >= 2400) score += 1;
        else if (maxFreqMhz > 0 && maxFreqMhz < 2000) score -= 2;

        if (cores > 0 && cores <= 4) score -= 2;

        if (performanceClass >= 33) score += 2;
        else if (performanceClass >= 31) score += 1;

        String g = gpu == null ? "" : gpu.toLowerCase(Locale.ROOT);
        if (g.contains("powervr")) score -= 2;
        else if (g.matches(".*mali-(t\\d+|g[1-5]\\d)\\b.*")) score -= 1;
        else if (g.matches(".*adreno \\(tm\\) ?[7-9]\\d\\d.*") || g.matches(".*adreno [7-9]\\d\\d.*")) score += 1;

        if (score >= 4) return Tier.HIGH;
        if (score <= 0) return Tier.LOW;
        return Tier.MID;
    }

    /**
     * Higher tiers keep the scene at the screen's resolution; the more pixels a screen has, the
     * sooner the scene is rendered smaller and upscaled. The dynamic resolution is on everywhere:
     * it costs nothing while frames are fast and the thermal guard works through it.
     */
    static Recommendation recommend(Tier tier, long pixels) {
        int upscale;
        switch (tier) {
            case HIGH:
                upscale = pixels > 2_600_000L ? UPSCALE_ULTRA : UPSCALE_OFF;
                break;
            case MID:
                upscale = pixels > 1_600_000L ? UPSCALE_ULTRA : UPSCALE_OFF;
                break;
            default:
                upscale = pixels > 1_600_000L ? UPSCALE_QUALITY : UPSCALE_ULTRA;
                break;
        }
        return new Recommendation(tier, POWER_BALANCED, upscale, true);
    }

    static Hardware detect(Context ctx, String gpuName, int screenW, int screenH) {
        long ramMb = 0;
        ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        if (am != null) {
            ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(info);
            ramMb = info.totalMem / (1024L * 1024L);
        }
        int perfClass = Build.VERSION.SDK_INT >= 31 ? Build.VERSION.MEDIA_PERFORMANCE_CLASS : 0;
        String soc = Build.VERSION.SDK_INT >= 31
            ? (Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL).trim()
            : Build.HARDWARE;
        return new Hardware(ramMb, Runtime.getRuntime().availableProcessors(), maxCpuFreqMhz(),
            perfClass, soc, gpuName, screenW, screenH);
    }

    static Recommendation recommendFor(Hardware hw) {
        return recommend(classify(hw.ramMb, hw.cores, hw.maxFreqMhz, hw.performanceClass, hw.gpu), hw.pixels());
    }

    /** The fastest core's maximum clock from cpufreq; 0 when the kernel does not expose it. */
    static int maxCpuFreqMhz() {
        int best = 0;
        File[] cpus = new File("/sys/devices/system/cpu").listFiles();
        if (cpus == null) return 0;
        for (File cpu : cpus) {
            if (!cpu.getName().matches("cpu\\d+")) continue;
            File f = new File(cpu, "cpufreq/cpuinfo_max_freq");
            try (BufferedReader r = new BufferedReader(new FileReader(f))) {
                String line = r.readLine();
                if (line != null) best = Math.max(best, (int) (Long.parseLong(line.trim()) / 1000L));
            } catch (Exception ignored) {
                // Unreadable on this kernel: this core simply does not count.
            }
        }
        return best;
    }

    // ------------------------------------------------------------ live status

    static final int THERMAL_UNKNOWN = -1;

    static final class Status {
        final int thermal;         // PowerManager.THERMAL_STATUS_*, or THERMAL_UNKNOWN
        final float headroom;      // forecast for 10 s; NaN when unknown
        final int batteryPercent;  // -1 when unknown
        final boolean charging;
        final boolean powerSave;
        final int systemGameMode;  // GameManager.GAME_MODE_*, 0 when unknown

        Status(int thermal, float headroom, int batteryPercent, boolean charging,
               boolean powerSave, int systemGameMode) {
            this.thermal = thermal;
            this.headroom = headroom;
            this.batteryPercent = batteryPercent;
            this.charging = charging;
            this.powerSave = powerSave;
            this.systemGameMode = systemGameMode;
        }

        boolean hot() {
            return thermal >= 3 /* SEVERE */ || (!Float.isNaN(headroom) && headroom >= 0.95f);
        }

        boolean warm() {
            return thermal >= 2 /* MODERATE */ || (!Float.isNaN(headroom) && headroom >= 0.85f);
        }
    }

    static Status readStatus(Context ctx) {
        int thermal = THERMAL_UNKNOWN;
        float headroom = Float.NaN;
        boolean powerSave = false;
        PowerManager pm = (PowerManager) ctx.getSystemService(Context.POWER_SERVICE);
        if (pm != null) {
            powerSave = pm.isPowerSaveMode();
            if (Build.VERSION.SDK_INT >= 29) thermal = pm.getCurrentThermalStatus();
            if (Build.VERSION.SDK_INT >= 30) {
                try {
                    headroom = pm.getThermalHeadroom(10);
                } catch (RuntimeException ignored) {
                    // Some vendors throw instead of returning NaN when the HAL is missing.
                }
            }
        }
        int percent = -1;
        boolean charging = false;
        Intent battery = ctx.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (battery != null) {
            int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            int scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
            if (level >= 0 && scale > 0) percent = level * 100 / scale;
            int plugged = battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0);
            charging = plugged != 0;
        }
        return new Status(thermal, headroom, percent, charging, powerSave, systemGameMode(ctx));
    }

    /** The game mode the player picked in the system's game dashboard (Android 12+), or 0. */
    static int systemGameMode(Context ctx) {
        if (Build.VERSION.SDK_INT < 31) return 0;
        try {
            android.app.GameManager gm = ctx.getSystemService(android.app.GameManager.class);
            return gm != null ? gm.getGameMode() : 0;
        } catch (RuntimeException e) {
            return 0;
        }
    }

    /**
     * The power mode a game session runs with: the system game dashboard's Performance or Battery
     * choice when the player made one there, otherwise the launcher's setting.
     */
    static String effectivePowerMode(int systemGameMode, String launcherMode) {
        if (systemGameMode == 2 /* GAME_MODE_PERFORMANCE */) return POWER_PERFORMANCE;
        if (systemGameMode == 3 /* GAME_MODE_BATTERY */) return POWER_BATTERY;
        if (POWER_PERFORMANCE.equals(launcherMode) || POWER_BATTERY.equals(launcherMode)) return launcherMode;
        return POWER_BALANCED;
    }

    // ------------------------------------------------------------ settings in Options.ini

    static String readPowerMode() {
        String v = OptionsIni.get("GXPowerMode");
        return effectivePowerMode(0, v);
    }

    /** The engine's dynamic resolution is on unless Options.ini says "off". */
    static boolean readDynamicResolution() {
        String v = OptionsIni.get("GXDynamicResolution");
        return v == null || !v.trim().equalsIgnoreCase("off");
    }
}
