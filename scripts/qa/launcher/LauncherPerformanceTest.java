package com.generalsx.zerohour;

import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;
import android.os.PowerManager;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Host checks for the launcher's performance page and pre-launch check (DeviceProfile, OptionsIni,
 * Preflight), run by scripts/qa/test-launcher-performance.py against stubs of the few Android
 * classes they touch.
 */
public final class LauncherPerformanceTest {
    private static int failures;

    private static void check(boolean ok, String what) {
        System.out.println((ok ? "PASS " : "FAIL ") + what);
        if (!ok) failures++;
    }

    private static String readText(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.ISO_8859_1);
    }

    private static void write(File f, String text) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), text.getBytes(StandardCharsets.ISO_8859_1));
    }

    // ------------------------------------------------------------ DeviceProfile

    private static void tiers() {
        DeviceProfile.Tier t;
        t = DeviceProfile.classify(12000, 8, 3300, 34, "Adreno (TM) 750");
        check(t == DeviceProfile.Tier.HIGH, "flagship Snapdragon is HIGH (" + t + ")");
        t = DeviceProfile.classify(8000, 8, 3000, 0, "Mali-G715");
        check(t == DeviceProfile.Tier.HIGH, "flagship Mali-G715 without a performance class is HIGH (" + t + ")");
        t = DeviceProfile.classify(6000, 8, 2400, 0, "Mali-G68");
        check(t == DeviceProfile.Tier.MID, "6 GB / 2.4 GHz / Mali-G68 is MID (" + t + ")");
        t = DeviceProfile.classify(4000, 8, 2000, 0, "Mali-G52");
        check(t == DeviceProfile.Tier.LOW, "4 GB / 2.0 GHz / Mali-G52 is LOW (" + t + ")");
        t = DeviceProfile.classify(3000, 4, 1800, 0, "PowerVR Rogue GE8320");
        check(t == DeviceProfile.Tier.LOW, "3 GB quad-core PowerVR is LOW (" + t + ")");
        t = DeviceProfile.classify(4000, 8, 2400, 0, "Mali-G76");
        check(t == DeviceProfile.Tier.MID, "4 GB / 2.4 GHz / Mali-G76 is MID (" + t + ")");
        t = DeviceProfile.classify(4000, 8, 2400, 0, "Mali-T880");
        check(t == DeviceProfile.Tier.LOW, "the same with a Mali-T880 is penalised to LOW (" + t + ")");
        t = DeviceProfile.classify(6000, 8, 2400, 0, "Mali-G310");
        check(t == DeviceProfile.Tier.MID, "Mali-G310 is not mistaken for a G31 (" + t + ")");
        t = DeviceProfile.classify(0, 0, 0, 0, "");
        check(t == DeviceProfile.Tier.LOW, "nothing known is LOW, never HIGH (" + t + ")");
    }

    private static void recommendations() {
        DeviceProfile.Recommendation r;
        r = DeviceProfile.recommend(DeviceProfile.Tier.HIGH, 2400L * 1080);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_OFF, "HIGH at 2400x1080 renders at full size");
        r = DeviceProfile.recommend(DeviceProfile.Tier.HIGH, 3200L * 1440);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_ULTRA, "HIGH at 1440p upscales from 77%");
        r = DeviceProfile.recommend(DeviceProfile.Tier.MID, 1600L * 720);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_OFF, "MID at 720p renders at full size");
        r = DeviceProfile.recommend(DeviceProfile.Tier.MID, 2400L * 1080);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_ULTRA, "MID at 1080p upscales from 77%");
        r = DeviceProfile.recommend(DeviceProfile.Tier.LOW, 1600L * 720);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_ULTRA, "LOW at 720p upscales from 77%");
        r = DeviceProfile.recommend(DeviceProfile.Tier.LOW, 2400L * 1080);
        check(r.upscaleIndex == DeviceProfile.UPSCALE_QUALITY, "LOW at 1080p upscales from 67%");
        for (DeviceProfile.Tier tier : DeviceProfile.Tier.values()) {
            r = DeviceProfile.recommend(tier, 2400L * 1080);
            check(DeviceProfile.POWER_BALANCED.equals(r.powerMode) && r.dynamicResolution,
                tier + ": balanced power, dynamic resolution on");
        }
    }

    private static void powerModes() {
        check(DeviceProfile.effectivePowerMode(0, null).equals("balanced"), "no setting is balanced");
        check(DeviceProfile.effectivePowerMode(0, "battery").equals("battery"), "launcher battery is kept");
        check(DeviceProfile.effectivePowerMode(0, "turbo").equals("balanced"), "unknown value is balanced");
        check(DeviceProfile.effectivePowerMode(1, "battery").equals("battery"), "system STANDARD does not override");
        check(DeviceProfile.effectivePowerMode(2, "battery").equals("performance"), "system PERFORMANCE overrides");
        check(DeviceProfile.effectivePowerMode(3, "performance").equals("battery"), "system BATTERY overrides");
    }

    private static Context context(final File files, final File cache, final Intent battery) {
        return new Context() {
            @Override public Object getSystemService(String name) {
                if (ACTIVITY_SERVICE.equals(name)) return new android.app.ActivityManager();
                if (POWER_SERVICE.equals(name)) return new PowerManager();
                return null;
            }
            @Override public <T> T getSystemService(Class<T> c) {
                return c == android.app.GameManager.class ? c.cast(new android.app.GameManager()) : null;
            }
            @Override public Intent registerReceiver(Object receiver, IntentFilter filter) {
                return Intent.ACTION_BATTERY_CHANGED.equals(filter.action) ? battery : null;
            }
            @Override public String getString(int id) { return "s" + id; }
            @Override public String getString(int id, Object... args) { return "s" + id + Arrays.toString(args); }
            @Override public File getFilesDir() { return files; }
            @Override public File getCacheDir() { return cache; }
        };
    }

    private static void status(File root) {
        Intent battery = new Intent().putExtra(BatteryManager.EXTRA_LEVEL, 37)
            .putExtra(BatteryManager.EXTRA_SCALE, 50).putExtra(BatteryManager.EXTRA_PLUGGED, 0);
        System.setProperty("stub.thermal", "2");
        System.setProperty("stub.headroom", "0.5");
        System.setProperty("stub.gameMode", "3");
        DeviceProfile.Status s = DeviceProfile.readStatus(context(root, root, battery));
        check(s.batteryPercent == 74 && !s.charging, "battery level is scaled (37/50 = 74%), unplugged");
        check(s.thermal == 2 && s.warm() && !s.hot(), "MODERATE is warm, not hot");
        check(s.systemGameMode == 3, "system game mode is read");
        System.setProperty("stub.thermal", "0");
        System.setProperty("stub.headroom", "0.97");
        s = DeviceProfile.readStatus(context(root, root, null));
        check(s.hot(), "headroom 0.97 is hot even at status NONE");
        check(s.batteryPercent == -1, "no battery intent means unknown, not 0%");
        System.setProperty("stub.headroom", "NaN");
        s = DeviceProfile.readStatus(context(root, root, null));
        check(!s.warm() && !s.hot(), "NaN headroom is ignored");

        System.setProperty("stub.totalMem", String.valueOf(6L * 1024 * 1024 * 1024));
        DeviceProfile.Hardware hw = DeviceProfile.detect(context(root, root, null), "Mali-G68", 2400, 1080);
        check(hw.ramMb == 6144 && hw.screenW == 2400 && hw.pixels() == 2400L * 1080, "detect() reads RAM and screen");
    }

    // ------------------------------------------------------------ OptionsIni

    private static void optionsIni(File root) throws IOException {
        File defaults = new File(root, "game/DefaultOptions.ini");
        File target = new File(root, "user/Options.ini");
        write(defaults, "Resolution = 1920 1080\nGXUiScale = 125\nStaticGameLOD = High\n");

        Map<String, String> change = new LinkedHashMap<>();
        change.put("GXPowerMode", "battery");
        OptionsIni.update(target, defaults, change);
        check(readText(target).equals("Resolution = 1920 1080\nGXUiScale = 125\nStaticGameLOD = High\nGXPowerMode = battery\n"),
            "a new Options.ini starts from DefaultOptions.ini");
        check(readText(defaults).equals("Resolution = 1920 1080\nGXUiScale = 125\nStaticGameLOD = High\n"),
            "DefaultOptions.ini is never written");

        write(target, "; comment\nResolution = 1280 720\nIPAddress =\nGXUpscale = 77\nGXPowerMode = performance\nGXUpscale = 59\nPlayerName = Jörg\n");
        change.clear();
        change.put("GXUpscale", "67");
        change.put("GXPowerMode", null);
        change.put("GXDynamicResolution", "off");
        OptionsIni.update(target, defaults, change);
        String text = readText(target);
        check(text.equals("; comment\nResolution = 1280 720\nIPAddress =\nGXUpscale = 67\nPlayerName = Jörg\nGXDynamicResolution = off\n"),
            "keys replaced in place, duplicates dropped, null removes, comments/empty values/Latin-1 kept: " + text.replace("\n", "|"));
        Map<String, String> read = OptionsIni.read(target);
        check("".equals(read.get("IPAddress")) && "67".equals(read.get("GXUpscale")) && !read.containsKey("GXPowerMode"),
            "read() keeps empty values and sees the update");
        check(!new File(target.getPath() + ".tmp").exists(), "no temporary file is left behind");

        System.setProperty("stub.userDataDir", target.getParent());
        check("67".equals(OptionsIni.get("GXUpscale")) && OptionsIni.get("IPAddress") == null,
            "get() resolves through file() and treats empty as unset");
        check(!DeviceProfile.readDynamicResolution(), "GXDynamicResolution = off is read as off");
        check(DeviceProfile.readPowerMode().equals("balanced"), "a removed GXPowerMode reads as balanced");
    }

    // ------------------------------------------------------------ Preflight

    private static void preflight(File root) throws IOException {
        File cache = new File(root, "cache");
        File files = new File(root, "files");
        long now = System.currentTimeMillis();
        long old = now - Preflight.STALE_MS - 1000;

        File datapack = new File(cache, "generalsonline-datapack.zip");
        File logs = new File(cache, "generalszh-logs.zip");
        File part = new File(files, "update/3695/libmain.so.part");
        File tmp = new File(files, "update/manifest.json.tmp");
        File engine = new File(files, "update/3695/libmain.so");
        File shaders = new File(files, "shader-cache/programs.bin");
        File save = new File(root, "user/Save/00000001.sav");
        File fresh = new File(files, "update/3696/libmain60.so.part");
        for (File f : new File[] { datapack, logs, part, tmp, engine, shaders, save, fresh }) {
            write(f, "0123456789");
            f.setLastModified(old);
        }
        fresh.setLastModified(now);

        List<File> found = Preflight.temporaryFiles(cache, files, now);
        check(found.containsAll(Arrays.asList(datapack, logs, part, tmp)) && found.size() == 4,
            "leftovers: abandoned data pack, log zip, .part and .tmp under update/ (" + found + ")");
        check(!found.contains(fresh), "a .part written moments ago is a download in progress, not a leftover");

        long freed = Preflight.clean(found);
        check(freed == 40, "clean() reports the bytes it freed (" + freed + ")");
        check(!datapack.exists() && !part.exists() && !tmp.exists() && !logs.exists(), "leftovers are gone");
        check(engine.exists() && shaders.exists() && save.exists() && fresh.exists(),
            "installed engine, shader cache, saves and live downloads are untouched");

        File driverTmp = new File(files, "custom_driver.tmp/lib/libvulkan.so");
        write(driverTmp, "0123456789");
        driverTmp.getParentFile().getParentFile().setLastModified(old);
        found = Preflight.temporaryFiles(cache, files, now);
        check(found.size() == 1 && Preflight.clean(found) == 10 && !driverTmp.getParentFile().getParentFile().exists(),
            "an abandoned driver import folder is removed as a whole");

        check(Preflight.formatSize(5L * 1024 * 1024).equals(String.format(java.util.Locale.getDefault(), "%d MB", 5)),
            "formatSize in MB");
        check(Preflight.formatSize(10).endsWith("KB") && Preflight.formatSize(10).startsWith("1"),
            "formatSize never shows 0 KB for a non-empty file");

        System.setProperty("stub.gamePath", new File(root, "missing").getPath());
        DeviceProfile.Status cool = new DeviceProfile.Status(0, Float.NaN, 80, false, false, 0);
        List<Preflight.Check> checks = Preflight.run(context(files, cache, null), cool);
        check(Preflight.worst(checks) == Preflight.Level.BLOCK && checks.get(0).action == Preflight.Action.PICK_FOLDER,
            "a missing game folder blocks the launch and offers the folder picker");

        System.setProperty("stub.gamePath", root.getPath());
        checks = Preflight.run(context(files, cache, null), cool);
        check(Preflight.worst(checks) == Preflight.Level.OK, "everything fine is OK (" + checks.size() + " checks)");

        DeviceProfile.Status hotLow = new DeviceProfile.Status(3, Float.NaN, 9, false, false, 0);
        checks = Preflight.run(context(files, cache, null), hotLow);
        int warns = 0;
        for (Preflight.Check c : checks) if (c.level == Preflight.Level.WARN) warns++;
        check(Preflight.worst(checks) == Preflight.Level.WARN && warns == 2,
            "hot and 9% unplugged are two warnings, never a block");
        DeviceProfile.Status charging = new DeviceProfile.Status(0, Float.NaN, 9, true, false, 0);
        checks = Preflight.run(context(files, cache, null), charging);
        check(Preflight.worst(checks) == Preflight.Level.OK, "9% while charging is not a warning");
    }

    public static void main(String[] args) throws Exception {
        File root = new File(args[0]);
        tiers();
        recommendations();
        powerModes();
        status(root);
        optionsIni(root);
        preflight(root);
        System.out.println(failures == 0 ? "ALL PASS" : failures + " FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }
}
