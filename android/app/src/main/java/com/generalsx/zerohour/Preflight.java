package com.generalsx.zerohour;

import android.content.Context;
import android.os.StatFs;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * What is checked before the game starts, and the temporary files the launcher may clean up.
 *
 * GeneralsX @feature Claude 12/12/2026 "Play" used to start the engine whatever the state of the
 * install: no game folder, a full disk, a phone already too hot to hold its clocks. The engine
 * then failed somewhere deep in its startup, or ran into the throttling it could not recover from,
 * and the player saw a black screen or a slideshow with no reason given. These checks run in a few
 * milliseconds on the launcher's thread and say, in the player's language, what would go wrong and
 * what to do about it. Only a missing game folder blocks the launch; everything else is a warning
 * the player can play through.
 */
final class Preflight {
    private Preflight() {}

    enum Level { OK, WARN, BLOCK }

    enum Action { NONE, PICK_FOLDER, CLEAN, OPEN_PERFORMANCE }

    static final class Check {
        final Level level;
        final int titleRes;
        final String detail;
        final Action action;

        Check(Level level, int titleRes, String detail, Action action) {
            this.level = level;
            this.titleRes = titleRes;
            this.detail = detail;
            this.action = action;
        }
    }

    // Shared storage holds saves, replays and Options.ini; the app's own storage holds engine
    // updates, the shader caches and the logs.
    static final long LOW_SHARED_BYTES = 300L * 1024 * 1024;
    static final long LOW_PRIVATE_BYTES = 200L * 1024 * 1024;
    static final int LOW_BATTERY_PERCENT = 15;

    static List<Check> run(Context ctx, DeviceProfile.Status status) {
        List<Check> checks = new ArrayList<>();

        String gamePath = SetupActivity.getSavedGamePath(ctx);
        if (gamePath == null || !SetupActivity.isValidGameFolder(new File(gamePath))) {
            checks.add(new Check(Level.BLOCK, R.string.preflight_game_folder,
                ctx.getString(R.string.preflight_game_folder_missing), Action.PICK_FOLDER));
        } else {
            checks.add(new Check(Level.OK, R.string.preflight_game_folder,
                ctx.getString(R.string.preflight_game_folder_ok), Action.NONE));
        }

        long shared = freeBytes(DataPackInstaller.userDataDir());
        long own = freeBytes(ctx.getFilesDir());
        boolean lowShared = shared >= 0 && shared < LOW_SHARED_BYTES;
        boolean lowOwn = own >= 0 && own < LOW_PRIVATE_BYTES;
        long shown = Math.min(shared < 0 ? Long.MAX_VALUE : shared, own < 0 ? Long.MAX_VALUE : own);
        if (lowShared || lowOwn) {
            checks.add(new Check(Level.WARN, R.string.preflight_storage,
                ctx.getString(R.string.preflight_storage_low, formatSize(shown)),
                temporaryBytes(ctx) > 0 ? Action.CLEAN : Action.NONE));
        } else if (shown != Long.MAX_VALUE) {
            checks.add(new Check(Level.OK, R.string.preflight_storage,
                ctx.getString(R.string.preflight_storage_ok, formatSize(shown)), Action.NONE));
        }

        if (status.hot()) {
            checks.add(new Check(Level.WARN, R.string.preflight_temperature,
                ctx.getString(R.string.preflight_temperature_hot), Action.OPEN_PERFORMANCE));
        } else if (status.warm()) {
            checks.add(new Check(Level.WARN, R.string.preflight_temperature,
                ctx.getString(R.string.preflight_temperature_warm), Action.NONE));
        } else if (status.thermal != DeviceProfile.THERMAL_UNKNOWN) {
            checks.add(new Check(Level.OK, R.string.preflight_temperature,
                ctx.getString(R.string.preflight_temperature_ok), Action.NONE));
        }

        if (status.batteryPercent >= 0 && status.batteryPercent < LOW_BATTERY_PERCENT && !status.charging) {
            checks.add(new Check(Level.WARN, R.string.preflight_battery,
                ctx.getString(R.string.preflight_battery_low, status.batteryPercent), Action.OPEN_PERFORMANCE));
        } else if (status.powerSave) {
            checks.add(new Check(Level.WARN, R.string.preflight_battery,
                ctx.getString(R.string.preflight_battery_saver), Action.NONE));
        }

        long leftovers = temporaryBytes(ctx);
        if (leftovers > 0) {
            checks.add(new Check(Level.WARN, R.string.preflight_leftovers,
                ctx.getString(R.string.preflight_leftovers_found, formatSize(leftovers)), Action.CLEAN));
        }
        return checks;
    }

    static Level worst(List<Check> checks) {
        Level worst = Level.OK;
        for (Check c : checks) {
            if (c.level.ordinal() > worst.ordinal()) worst = c.level;
        }
        return worst;
    }

    static long freeBytes(File dir) {
        File probe = dir;
        while (probe != null && !probe.exists()) probe = probe.getParentFile();
        if (probe == null) return -1;
        try {
            return new StatFs(probe.getPath()).getAvailableBytes();
        } catch (IllegalArgumentException e) {
            return -1;
        }
    }

    // ------------------------------------------------------------ temporary files
    //
    // Only files the launcher itself creates and abandons when it is interrupted: a data pack or
    // log archive downloaded/zipped into the cache, an update payload whose download stopped half
    // way, a driver import that did not finish. Never the shader caches (deleting those buys back
    // space at the price of stutter the next time every effect compiles again), never saves,
    // replays, logs the player may still want to share, or anything inside the game folder.

    // A download or export still running writes its file continuously; one nobody has touched for
    // this long was abandoned. The data pack can keep downloading after its screen is left, so the
    // file's name alone does not prove it is a leftover.
    static final long STALE_MS = 10L * 60 * 1000;

    static List<File> temporaryFiles(Context ctx) {
        return temporaryFiles(ctx.getCacheDir(), ctx.getFilesDir(), System.currentTimeMillis());
    }

    /** The same list for explicit folders; scripts/qa/test-launcher-performance.py drives this. */
    static List<File> temporaryFiles(File cache, File files, long nowMs) {
        List<File> found = new ArrayList<>();
        addIfStale(found, new File(cache, "generalsonline-datapack.zip"), nowMs);
        addIfStale(found, new File(cache, "generalszh-logs.zip"), nowMs);
        addIfStale(found, new File(files, "custom_driver.tmp"), nowMs);
        collectPartial(found, new File(files, "update"), nowMs);
        return found;
    }

    private static void addIfStale(List<File> found, File f, long nowMs) {
        if (f.exists() && nowMs - f.lastModified() >= STALE_MS) found.add(f);
    }

    private static void collectPartial(List<File> found, File dir, long nowMs) {
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File c : children) {
            if (c.isDirectory()) {
                collectPartial(found, c, nowMs);
            } else if (c.getName().endsWith(".part") || c.getName().endsWith(".tmp")) {
                addIfStale(found, c, nowMs);
            }
        }
    }

    static long temporaryBytes(Context ctx) {
        long total = 0;
        for (File f : temporaryFiles(ctx)) total += sizeOf(f);
        return total;
    }

    /** Deletes the temporary files; returns the bytes freed. */
    static long cleanTemporaryFiles(Context ctx) {
        return clean(temporaryFiles(ctx));
    }

    static long clean(List<File> leftovers) {
        long freed = 0;
        for (File f : leftovers) {
            long size = sizeOf(f);
            if (deleteRecursively(f)) freed += size;
        }
        return freed;
    }

    static long sizeOf(File f) {
        if (f.isFile()) return f.length();
        long total = 0;
        File[] children = f.listFiles();
        if (children != null) {
            for (File c : children) total += sizeOf(c);
        }
        return total;
    }

    private static boolean deleteRecursively(File f) {
        File[] children = f.listFiles();
        if (children != null) {
            for (File c : children) deleteRecursively(c);
        }
        return f.delete() || !f.exists();
    }

    static String formatSize(long bytes) {
        if (bytes >= 1024L * 1024 * 1024) {
            return String.format(java.util.Locale.getDefault(), "%.1f GB", bytes / (1024.0 * 1024 * 1024));
        }
        if (bytes >= 1024L * 1024) {
            return String.format(java.util.Locale.getDefault(), "%d MB", bytes / (1024L * 1024));
        }
        return String.format(java.util.Locale.getDefault(), "%d KB", Math.max(1, bytes / 1024));
    }
}
