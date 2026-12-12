package com.generalsx.zerohour;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.util.Log;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Iterator;
import java.util.zip.GZIPInputStream;

/**
 * GeneralsX @feature Android port 27/09/2026 Updates without reinstalling the APK.
 *
 * The repository's {@code updates} branch holds one commit: {@code manifest.json}, its signature
 * {@code manifest.json.sig}, and, when there is one, a newer engine ({@code engine/<seq>/
 * libmain.so.gz}, {@code libmain60.so.gz}). The launcher fetches the manifest, and uses it only if
 *
 * <ul>
 *   <li>the signature verifies against the public-only APK asset (ECDSA P-256 over the exact bytes;
 *       the private key never enters the repository -- see docs/HOWTO/PUBLISH_UPDATE.md), and</li>
 *   <li>its {@code serial} is not lower than the last one accepted, so an old signed manifest
 *       cannot be replayed to roll players back.</li>
 * </ul>
 *
 * Nothing is secret here: the manifest is public, and so are the service addresses in it. What
 * the signature guards against is substitution -- a changed file, whether on the way or in the
 * repository, is refused.
 *
 * What a verified manifest can carry:
 * <ul>
 *   <li>{@code config}: string values written to {@code files/update/remote_config.ini}, read by
 *       the engine at startup (GXRemoteConfig.h) -- today the STUN and TURN server lists.</li>
 *   <li>{@code support}: url, sha256 and size of {@code support.json}, the Help page's
 *       "Support the project" card ({@link SupportLinks}).</li>
 *   <li>{@code engine}: a newer engine build. Its files are downloaded, checked against the
 *       SHA-256 in the (signed) manifest, and loaded instead of the APK's own by
 *       {@link GeneralsZHActivity} -- but only when its {@code seq} is higher than the APK's
 *       bundled engine (assets/engine_build.txt, the commit count it was built at) and the
 *       libraries it was linked against ({@code requires_libs}) are exactly the ones this APK
 *       installed. An engine that twice fails to reach the main menu is dropped
 *       ({@link #noteEngineBoot}).</li>
 * </ul>
 */
final class UpdateManager {
    private static final String TAG = "GXUpdate";

    // GeneralsX @feature Codex 06/10/2026 Independent repository and public signing identity.
    static final String BASE_URL = UpdateTrust.BASE_URL;

    static final String[] ENGINE_LIBS = { "libmain.so", "libmain60.so" };

    private static final String PREFS = "gx_update_own_v1";
    private static final String KEY_SERIAL = "serial";
    private static final String KEY_AUTO = "auto_check";
    private static final String KEY_LAST_CHECK = "last_check";
    private static final String KEY_DEPS_OK_FOR = "deps_ok_for";
    private static final String KEY_DATAPACK_LATEST = "datapack_latest";
    private static final String KEY_SETTINGS_DATE = "settings_date";

    // GeneralsX @feature ChatGPT 10/10/2026 Real transfer progress callback for the launcher.
    static final int PROGRESS_CHECKING = 0;
    static final int PROGRESS_DOWNLOADING = 1;
    static final int PROGRESS_VERIFYING = 2;
    static final int PROGRESS_INSTALLING = 3;

    static final class ProgressEvent {
        final int stage, fileIndex, fileCount;
        final String file;
        final long received, total;
        ProgressEvent(int stage, String file, int fileIndex, int fileCount,
                      long received, long total) {
            this.stage = stage;
            this.file = file;
            this.fileIndex = fileIndex;
            this.fileCount = fileCount;
            this.received = received;
            this.total = total;
        }
    }

    interface ProgressListener {
        /** Called on the worker thread; UI consumers must post to the main thread. */
        void onProgress(ProgressEvent event);
    }

    private static void report(ProgressListener listener, int stage, String file,
                               int index, int count, long received, long total) {
        if (listener != null) {
            listener.onProgress(new ProgressEvent(stage, file, index, count, received, total));
        }
    }

    private UpdateManager() {
    }

    // ---------------------------------------------------------------------------------------
    // Paths

    static File updateDir(Context ctx) {
        return new File(ctx.getFilesDir(), "update");
    }

    private static File engineRoot(Context ctx) {
        return new File(updateDir(ctx), "engine_own_v1");
    }

    private static File activeEngineMarker(Context ctx) {
        return new File(updateDir(ctx), "engine_active_own_v1.txt");
    }

    /** Written before an updated engine is loaded, deleted by the engine at its main menu. */
    private static File bootPendingMarker(Context ctx) {
        return new File(updateDir(ctx), "boot_pending");
    }

    private static File badEngineMarker(Context ctx) {
        return new File(updateDir(ctx), "engine_bad_own_v1.txt");
    }

    // GeneralsX @bugfix Claude 12/12/2026 Every decision the updater makes, on the device, in a file
    // the Logs screen shares. Until now they went to logcat only, which a player cannot read: an
    // engine that was dropped after two failed starts, or skipped for a library mismatch, left the
    // Updates card saying "Everything is up to date" next to the built-in build, with no trace why.
    static final String UPDATE_LOG = "update.log";
    private static final long UPDATE_LOG_MAX_BYTES = 64 * 1024;

    static File updateLogFile(Context ctx) {
        return new File(updateDir(ctx), UPDATE_LOG);
    }

    static synchronized void logEvent(Context ctx, String message) {
        Log.i(TAG, message);
        File log = updateLogFile(ctx);
        File dir = log.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) {
            return;
        }
        if (log.length() > UPDATE_LOG_MAX_BYTES) {
            File previous = new File(dir, UPDATE_LOG + ".prev");
            previous.delete();
            log.renameTo(previous);
        }
        String stamp = new java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", java.util.Locale.US)
            .format(new java.util.Date());
        try (OutputStream out = new FileOutputStream(log, true)) {
            out.write((stamp + " " + message + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w(TAG, "cannot write " + log, e);
        }
    }

    /** The updated engine that was switched off after failed starts, or 0. */
    static int disabledEngineSeq(Context ctx) {
        return readInt(badEngineMarker(ctx));
    }

    // ---------------------------------------------------------------------------------------
    // Settings

    static boolean isAutoCheckEnabled(Context ctx) {
        return prefs(ctx).getBoolean(KEY_AUTO,
            ctx.getSharedPreferences("gx_update", Context.MODE_PRIVATE).getBoolean(KEY_AUTO, true));
    }

    static void setAutoCheckEnabled(Context ctx, boolean enabled) {
        prefs(ctx).edit().putBoolean(KEY_AUTO, enabled).apply();
    }

    static long lastCheckMillis(Context ctx) {
        return prefs(ctx).getLong(KEY_LAST_CHECK, 0L);
    }

    /** When the settings in use were published, or null while only the built-in ones exist. */
    static java.util.Date settingsPublished(Context ctx) {
        String date = prefs(ctx).getString(KEY_SETTINGS_DATE, null);
        if (date == null || acceptedSerial(ctx) <= 0) {
            return null;
        }
        try {
            return new java.text.SimpleDateFormat("yyyy-MM-dd", java.util.Locale.US).parse(date);
        } catch (java.text.ParseException e) {
            return null;
        }
    }

    static int acceptedSerial(Context ctx) {
        return prefs(ctx).getInt(KEY_SERIAL, 0);
    }

    private static SharedPreferences prefs(Context ctx) {
        return ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // ---------------------------------------------------------------------------------------
    // Engine selection (called by GeneralsZHActivity before SDL loads the libraries)

    /** The commit count the APK's own engine was built at; 0 if the APK does not say. */
    static int bundledEngineSeq(Context ctx) {
        try (InputStream in = ctx.getAssets().open("engine_build.txt")) {
            String text = new String(readAll(in), StandardCharsets.US_ASCII).trim();
            return Integer.parseInt(text);
        } catch (IOException | NumberFormatException e) {
            return 0;
        }
    }

    /** The downloaded engine that is ready to run, or 0 if the APK's own engine should run. */
    static int activeEngineSeq(Context ctx) {
        int seq = readInt(activeEngineMarker(ctx));
        if (seq <= 0 || seq <= bundledEngineSeq(ctx) || seq == readInt(badEngineMarker(ctx))) {
            return 0;
        }
        for (String lib : ENGINE_LIBS) {
            if (!new File(new File(engineRoot(ctx), Integer.toString(seq)), lib).isFile()) {
                return 0;
            }
        }
        if (!dependenciesStillMatch(ctx, seq)) {
            return 0;
        }
        return seq;
    }

    /** Absolute path of an updated engine library, or null to load the APK's own. */
    static String activeEngineLibrary(Context ctx, String libName) {
        if (!libName.equals("libmain.so") && !libName.equals("libmain60.so")) {
            return null;
        }
        int seq = activeEngineSeq(ctx);
        if (seq == 0) {
            return null;
        }
        return new File(new File(engineRoot(ctx), Integer.toString(seq)), libName).getAbsolutePath();
    }

    /**
     * Record that an updated engine is about to start. If the marker is still there from the
     * previous start of the same engine -- it never reached the main menu -- count it; on the
     * second such failure the engine is marked bad and the APK's own runs from then on.
     * @return true if the updated engine may be used for this start.
     */
    static boolean noteEngineBoot(Context ctx, int seq) {
        File pending = bootPendingMarker(ctx);
        int failures = 0;
        if (pending.isFile()) {
            String[] parts = readText(pending).trim().split(" ");
            if (parts.length == 2 && Integer.toString(seq).equals(parts[0])) {
                try {
                    failures = Integer.parseInt(parts[1]) + 1;
                } catch (NumberFormatException ignored) {
                    failures = 1;
                }
            }
        }
        if (failures >= 2) {
            logEvent(ctx, "boot: engine " + seq + " failed to reach the main menu twice; switched off,"
                + " the APK's engine " + bundledEngineSeq(ctx) + " runs instead");
            writeText(badEngineMarker(ctx), Integer.toString(seq));
            pending.delete();
            return false;
        }
        writeText(pending, seq + " " + failures);
        logEvent(ctx, "boot: starting updated engine " + seq
            + (failures > 0 ? " (previous start did not reach the main menu)" : ""));
        return true;
    }

    // ---------------------------------------------------------------------------------------
    // Checking

    static final class Result {
        boolean ok;
        String error;
        int serial;
        boolean configUpdated;
        boolean supportUpdated;
        int engineSeq;              // engine offered by the manifest, 0 if none
        boolean engineDownloaded;   // newly downloaded and ready for the next start
        boolean engineIncompatible; // offered but built against other libraries -- needs a new APK
        boolean engineDisabled;     // offered, but switched off on this device after failed starts
        boolean engineRetried;      // a switched-off engine re-armed because the player asked
        boolean offline;            // no network: nothing changed, the last good update stays in use
        String datapackAvailable;   // newer community data on the GeneralsOnline CDN, not yet installed
        String datapackInstalled;   // community data updated by this check
    }

    /** A value from the verified settings (files/update/remote_config.ini), or fallback. */
    static String remoteConfig(Context ctx, String key, String fallback) {
        File file = new File(updateDir(ctx), "remote_config.ini");
        if (file.isFile()) {
            for (String line : readText(file).split("\n")) {
                int eq = line.indexOf('=');
                if (!line.startsWith("#") && eq > 0 && line.substring(0, eq).equals(key)) {
                    String value = line.substring(eq + 1).trim();
                    return value.isEmpty() ? fallback : value;
                }
            }
        }
        return fallback;
    }

    /**
     * Blocking; call off the UI thread. Always applies the signed settings (network servers, the
     * PC checksum: a few lines, and the game needs them current whichever screen checked) and
     * notices a newer community data patch; the patch itself is installed by the multiplayer
     * screen (checkDatapackOnly).
     * @param withEngine also download a newer engine -- the Updates card on the home screen, which
     *        is the engine's place; the multiplayer screen passes false.
     */
    static synchronized Result check(Context ctx, boolean withEngine) {
        return check(ctx, withEngine, null);
    }

    // GeneralsX @feature ChatGPT 10/10/2026 Keep the old call path unchanged.
    static synchronized Result check(Context ctx, boolean withEngine, ProgressListener listener) {
        return check(ctx, withEngine, listener, false);
    }

    /**
     * @param retryDisabled the player pressed Check for updates: an offered engine that was switched
     *        off after failed starts gets its two starts again (the boot marker still protects them).
     */
    static synchronized Result check(Context ctx, boolean withEngine, ProgressListener listener,
                                     boolean retryDisabled) {
        Result r = checkOnce(ctx, withEngine, listener, retryDisabled);
        logEvent(ctx, "check: " + (r.ok ? "ok" : "failed (" + r.error + ")")
            + " serial=" + r.serial + " accepted=" + acceptedSerial(ctx)
            + " offered_engine=" + r.engineSeq + " bundled=" + bundledEngineSeq(ctx)
            + " active=" + readInt(activeEngineMarker(ctx)) + " disabled=" + disabledEngineSeq(ctx)
            + (r.engineDownloaded ? " engine_downloaded" : "")
            + (r.engineIncompatible ? " engine_needs_new_apk" : "")
            + (r.engineDisabled ? " engine_switched_off" : "")
            + (r.engineRetried ? " engine_retry_armed" : ""));
        return r;
    }

    private static Result checkOnce(Context ctx, boolean withEngine, ProgressListener listener,
                                    boolean retryDisabled) {
        Result r = new Result();
        report(listener, PROGRESS_CHECKING, "", 0, ENGINE_LIBS.length, 0, -1);
        try {
            byte[] manifestBytes = download(BASE_URL + "manifest.json", 256 * 1024);
            byte[] signatureText = download(BASE_URL + "manifest.json.sig", 16 * 1024);
            if (!verify(ctx, manifestBytes, signatureText)) {
                r.error = "signature";
                return r;
            }
            JSONObject manifest = new JSONObject(new String(manifestBytes, StandardCharsets.UTF_8));
            if (manifest.optInt("schema", 0) != 1
                    || !UpdateTrust.CHANNEL.equals(manifest.optString("channel", ""))) {
                r.error = "unsupported update channel or schema";
                return r;
            }
            r.serial = manifest.getInt("serial");
            if (r.serial <= 0) {
                r.error = "invalid manifest serial";
                return r;
            }
            if (r.serial < acceptedSerial(ctx)) {
                r.error = "older manifest (" + r.serial + " < " + acceptedSerial(ctx) + ")";
                return r;
            }

            File accepted = new File(updateDir(ctx), "manifest_own_v1.json");
            if (r.serial == acceptedSerial(ctx) && accepted.isFile()
                    && !java.util.Arrays.equals(readFile(accepted), manifestBytes)) {
                r.error = "manifest serial reused with different bytes";
                return r;
            }
            File dir = updateDir(ctx);
            if (!dir.isDirectory() && !dir.mkdirs()) {
                r.error = "cannot create " + dir;
                return r;
            }

            JSONObject config = manifest.optJSONObject("config");
            if (config != null) {
                r.configUpdated = writeRemoteConfig(ctx, config);
            }

            r.supportUpdated = applySupport(ctx, manifest.optJSONObject("support"));

            JSONObject engine = manifest.optJSONObject("engine");
            if (engine != null && withEngine) {
                applyEngine(ctx, engine, manifestBytes, signatureText, r, listener, retryDisabled);
            }

            noticeNewerDatapack(ctx, r);

            writeBytes(new File(dir, "manifest_own_v1.json"), manifestBytes);
            writeBytes(new File(dir, "manifest_own_v1.json.sig"), signatureText);
            SharedPreferences.Editor edit = prefs(ctx).edit();
            if (r.serial != acceptedSerial(ctx) || !prefs(ctx).contains(KEY_SETTINGS_DATE)) {
                // Players see the settings by date, not by serial. A manifest from before the
                // "published" field is dated by the day it arrived.
                String published = manifest.optString("published", "");
                edit.putString(KEY_SETTINGS_DATE, published.matches("\\d{4}-\\d{2}-\\d{2}")
                    ? published
                    : new java.text.SimpleDateFormat("yyyy-MM-dd", java.util.Locale.US)
                        .format(new java.util.Date()));
            }
            edit
                .putInt(KEY_SERIAL, r.serial)
                .putLong(KEY_LAST_CHECK, System.currentTimeMillis())
                .apply();
            r.ok = r.error == null;
        } catch (java.net.UnknownHostException | java.net.ConnectException
                 | java.net.SocketTimeoutException | java.net.NoRouteToHostException e) {
            // Offline is a normal state, not an error: the launcher and the game work without a
            // network, and whatever was verified last time (settings, engine) stays in use.
            r.offline = true;
            r.error = "offline";
        } catch (Exception e) {
            Log.w(TAG, "update check failed", e);
            String msg = e.getMessage();
            r.error = (msg == null || msg.isEmpty()) ? e.getClass().getSimpleName() : msg;
        }
        return r;
    }

    /**
     * GeneralsX @feature Android port 27/09/2026 The community data patch comes straight from
     * the GeneralsOnline CDN, verified by the SHA-256 in its own manifest (DataPackInstaller).
     * Only a player who installed it is kept current -- nothing is pushed on anyone else.
     *
     * The multiplayer screen's data card is where the patch is checked and installed
     * (checkDatapackOnly); the Updates card only notices a newer version (noticeNewerDatapack)
     * and points there.
     */
    private static void checkDatapack(Context ctx, Result r, boolean install,
                                      DataPackInstaller.Progress progress) {
        if (DataPackInstaller.installedVersion(ctx) == null) {
            return;
        }
        String latest = DataPackInstaller.latestVersion(ctx);
        if (latest == null) {
            return;
        }
        noteDatapackLatest(ctx, latest);
        if (!datapackUpdateWanted(ctx)) {
            return;
        }
        if (!install) {
            r.datapackAvailable = latest;
            return;
        }
        // The Updates card and the data card can both get here at once; the second one waits
        // for the first and then finds nothing left to do instead of downloading it again.
        synchronized (DataPackInstaller.INSTALL_LOCK) {
            if (!datapackUpdateWanted(ctx)) {
                return;
            }
            DataPackInstaller.Result result = DataPackInstaller.install(ctx, progress);
            if (result.ok) {
                r.datapackInstalled = result.version;
            } else {
                r.datapackAvailable = latest;
            }
        }
    }

    private static void noticeNewerDatapack(Context ctx, Result r) {
        if (DataPackInstaller.installedVersion(ctx) == null) {
            return;
        }
        noteDatapackLatest(ctx, DataPackInstaller.latestVersion(ctx));
        if (datapackNewerAvailable(ctx)) {
            r.datapackAvailable = datapackLatestSeen(ctx);
        }
    }

    /** The CDN has a patch version other than the installed one (as of the last check). */
    static boolean datapackNewerAvailable(Context ctx) {
        String installed = DataPackInstaller.installedVersion(ctx);
        String latest = datapackLatestSeen(ctx);
        return installed != null && latest != null && !latest.equals(installed);
    }

    /** The data patch part of check() alone. Blocking; call off the UI thread. */
    static Result checkDatapackOnly(Context ctx, boolean install, DataPackInstaller.Progress progress) {
        Result r = new Result();
        checkDatapack(ctx, r, install, progress);
        r.ok = true;
        return r;
    }

    static void noteDatapackLatest(Context ctx, String version) {
        if (version != null && !version.isEmpty()) {
            prefs(ctx).edit().putString(KEY_DATAPACK_LATEST, version).apply();
        }
    }

    /** The newest patch version the CDN reported at the last check, or null. */
    static String datapackLatestSeen(Context ctx) {
        return prefs(ctx).getString(KEY_DATAPACK_LATEST, null);
    }

    /**
     * An installed patch is out of date when the CDN has another version, or when it was
     * installed before the launcher computed the PC checksum from it -- then it is fetched once
     * more, so cross-play claims the number of the PC release this device actually has.
     */
    static boolean datapackUpdateWanted(Context ctx) {
        String installed = DataPackInstaller.installedVersion(ctx);
        if (installed == null) {
            return false;
        }
        String latest = datapackLatestSeen(ctx);
        return (latest != null && !latest.equals(installed)) || !DataPackInstaller.hasPcExeCrcSeed(ctx);
    }

    static boolean isUnmeteredNetwork(Context ctx) {
        android.net.ConnectivityManager cm =
            (android.net.ConnectivityManager) ctx.getSystemService(Context.CONNECTIVITY_SERVICE);
        return cm != null && !cm.isActiveNetworkMetered();
    }

    private static boolean writeRemoteConfig(Context ctx, JSONObject config) throws IOException {
        StringBuilder ini = new StringBuilder();
        ini.append("# Written by the launcher from a signed update manifest. Do not edit.\n");
        for (Iterator<String> it = config.keys(); it.hasNext(); ) {
            String key = it.next();
            String value = config.optString(key, "");
            if (!key.matches("[a-z0-9_]+") || value.indexOf('\n') >= 0) {
                continue;
            }
            ini.append(key).append('=').append(value).append('\n');
        }
        File file = new File(updateDir(ctx), "remote_config.ini");
        String before = file.isFile() ? readText(file) : "";
        String after = ini.toString();
        if (before.equals(after)) {
            return false;
        }
        writeBytes(file, after.getBytes(StandardCharsets.UTF_8));
        return true;
    }

    /**
     * GeneralsX @feature Android port 03/10/2026 The Help page's support card (SupportLinks). The
     * manifest names the file's SHA-256, so the file is as trusted as the signed manifest; a
     * manifest without the entry withdraws the card. A file that fails to download or to match is
     * not an error for the rest of the update: the previous verified copy stays.
     * @return whether the copy on disk changed.
     */
    private static boolean applySupport(Context ctx, JSONObject support) {
        File file = new File(updateDir(ctx), SupportLinks.FILE_NAME);
        if (support == null) {
            return file.exists() && file.delete();
        }
        String sha = support.optString("sha256", "");
        String url = support.optString("url", "");
        try {
            if (file.isFile() && sha256(file).equalsIgnoreCase(sha)) {
                return false;
            }
            if (!url.startsWith(BASE_URL)) {
                Log.w(TAG, "support file outside the updates branch: " + url);
                return false;
            }
            byte[] data = download(url, 256 * 1024);
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            if (!hex(digest.digest(data)).equalsIgnoreCase(sha)) {
                Log.w(TAG, "support file does not match the signed manifest");
                return false;
            }
            writeBytes(file, data);
            return true;
        } catch (Exception e) {
            Log.w(TAG, "support file not updated", e);
            return false;
        }
    }

    private static void applyEngine(Context ctx, JSONObject engine, byte[] manifestBytes,
                                    byte[] signatureText, Result r, ProgressListener listener,
                                    boolean retryDisabled) throws Exception {
        int seq = engine.optInt("seq", 0);
        r.engineSeq = seq;
        if (seq <= bundledEngineSeq(ctx) || seq < readInt(activeEngineMarker(ctx))) {
            return;
        }
        if (seq == readInt(badEngineMarker(ctx))) {
            if (!retryDisabled) {
                r.engineDisabled = true;
                return;
            }
            // Both start attempts again; a third and fourth failure switch it off again.
            badEngineMarker(ctx).delete();
            bootPendingMarker(ctx).delete();
            r.engineRetried = true;
        }
        JSONObject requires = engine.optJSONObject("requires_libs");
        if (requires == null || !librariesMatch(ctx, requires)) {
            r.engineIncompatible = true;
            return;
        }
        File target = new File(engineRoot(ctx), Integer.toString(seq));
        JSONObject files = engine.getJSONObject("files");
        if (files.length() != ENGINE_LIBS.length) {
            throw new IOException("engine entry must contain exactly both rate slots");
        }
        boolean all = true;
        for (int slot = 0; slot < ENGINE_LIBS.length; slot++) {
            String lib = ENGINE_LIBS[slot];
            JSONObject entry = files.optJSONObject(lib);
            if (entry == null) {
                all = false;
                break;
            }
            File out = new File(target, lib);
            String sha = entry.getString("sha256");
            String expectedUrl = BASE_URL + "engine/" + seq + "/" + lib + ".gz";
            long size = entry.getLong("size");
            if (!sha.matches("[a-fA-F0-9]{64}") || size <= 0 || size > 256L * 1024 * 1024
                    || !expectedUrl.equals(entry.getString("url"))) {
                throw new IOException("invalid engine file identity or URL");
            }
            if (out.isFile() && sha.equalsIgnoreCase(sha256(out))) {
                continue;
            }
            if (out.isFile() && readInt(activeEngineMarker(ctx)) == seq) {
                throw new IOException("cannot replace an activated engine with different bytes");
            }
            downloadEngineFile(expectedUrl, size, sha, out, listener, lib, slot + 1);
        }
        if (!all) {
            r.error = "engine entry is missing a library";
            return;
        }
        boolean wasActive = readInt(activeEngineMarker(ctx)) == seq;
        report(listener, PROGRESS_INSTALLING, "", ENGINE_LIBS.length, ENGINE_LIBS.length, 0, -1);
        // Retain the signed engine manifest independently of later settings-only updates.
        writeBytes(new File(target, "manifest.json"), manifestBytes);
        writeBytes(new File(target, "manifest.json.sig"), signatureText);
        writeBytes(activeEngineMarker(ctx), Integer.toString(seq).getBytes(StandardCharsets.US_ASCII));
        prefs(ctx).edit().putString(KEY_DEPS_OK_FOR, depsStamp(ctx, seq)).apply();
        pruneOtherEngines(ctx, seq);
        r.engineDownloaded = !wasActive;
        if (r.engineDownloaded) {
            logEvent(ctx, "install: engine " + seq + " verified and ready for the next start");
        }
    }

    // ---------------------------------------------------------------------------------------
    // Library compatibility

    private static boolean librariesMatch(Context ctx, JSONObject requires) throws IOException {
        File libDir = new File(ctx.getApplicationInfo().nativeLibraryDir);
        File[] installedLibraries = libDir.listFiles((dir, name) -> name.endsWith(".so")
            && !name.equals("libmain.so") && !name.equals("libmain60.so"));
        if (installedLibraries == null || installedLibraries.length != requires.length()) {
            logEvent(ctx, "libraries: this APK has " + (installedLibraries == null ? 0 : installedLibraries.length)
                + " native libraries besides the engine, the engine was built with " + requires.length());
            return false;
        }
        for (Iterator<String> it = requires.keys(); it.hasNext(); ) {
            String lib = it.next();
            if (!lib.matches("lib[A-Za-z0-9_+.-]+\\.so")
                    || lib.contains("..") || lib.equals("libmain.so") || lib.equals("libmain60.so")) {
                return false;
            }
            File installed = new File(libDir, lib);
            if (!installed.isFile() || !requires.optString(lib, "").equalsIgnoreCase(sha256(installed))) {
                logEvent(ctx, "libraries: the engine needs a different " + lib + " than this APK installed");
                return false;
            }
        }
        return true;
    }

    /** Re-checked after the APK itself is updated, since that replaces the libraries. */
    private static boolean dependenciesStillMatch(Context ctx, int seq) {
        try {
            File directory = new File(engineRoot(ctx), Integer.toString(seq));
            byte[] body = readFile(new File(directory, "manifest.json"));
            byte[] signature = readFile(new File(directory, "manifest.json.sig"));
            if (!verify(ctx, body, signature)) {
                return false;
            }
            JSONObject manifest = new JSONObject(new String(body, StandardCharsets.UTF_8));
            if (manifest.optInt("schema", 0) != 1
                    || !UpdateTrust.CHANNEL.equals(manifest.optString("channel", ""))) {
                return false;
            }
            JSONObject engine = manifest.getJSONObject("engine");
            if (engine.getInt("seq") != seq) {
                return false;
            }
            JSONObject files = engine.getJSONObject("files");
            if (files.length() != ENGINE_LIBS.length) {
                return false;
            }
            for (String lib : ENGINE_LIBS) {
                JSONObject entry = files.getJSONObject(lib);
                File installed = new File(directory, lib);
                if (installed.length() != entry.getLong("size")
                        || !sha256(installed).equalsIgnoreCase(entry.getString("sha256"))) {
                    return false;
                }
            }
            JSONObject requires = engine.getJSONObject("requires_libs");
            String stamp = depsStamp(ctx, seq);
            if (stamp.equals(prefs(ctx).getString(KEY_DEPS_OK_FOR, ""))) {
                return true;
            }
            if (librariesMatch(ctx, requires)) {
                prefs(ctx).edit().putString(KEY_DEPS_OK_FOR, stamp).apply();
                return true;
            }
        } catch (Exception e) {
            Log.w(TAG, "could not verify the retained engine metadata", e);
        }
        return false;
    }

    private static String depsStamp(Context ctx, int seq) {
        long installed = 0L;
        try {
            PackageInfo info = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), 0);
            installed = info.lastUpdateTime;
        } catch (Exception ignored) {
            // an unknown install time just forces a re-check
        }
        return seq + ":" + installed;
    }

    private static void pruneOtherEngines(Context ctx, int keep) {
        File[] dirs = engineRoot(ctx).listFiles();
        if (dirs == null) {
            return;
        }
        for (File d : dirs) {
            if (d.isDirectory() && !d.getName().equals(Integer.toString(keep))) {
                File[] files = d.listFiles();
                if (files != null) {
                    for (File f : files) {
                        f.delete();
                    }
                }
                d.delete();
            }
        }
    }

    // ---------------------------------------------------------------------------------------
    // Crypto and transfer

    static boolean verify(Context ctx, byte[] data, byte[] signatureText) {
        try (InputStream key = ctx.getAssets().open(UpdateTrust.PUBLIC_KEY_ASSET)) {
            return UpdateTrust.verify(readAll(key), data, signatureText);
        } catch (IOException e) {
            Log.w(TAG, "our public update key is not provisioned", e);
            return false;
        }
    }

    private static byte[] readFile(File file) throws IOException {
        try (InputStream input = new FileInputStream(file)) {
            return readAll(input);
        }
    }

    private static byte[] download(String url, int maxBytes) throws IOException {
        HttpURLConnection conn = open(url);
        try (InputStream in = conn.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                if (out.size() > maxBytes) {
                    throw new IOException("response too large: " + url);
                }
            }
            return out.toByteArray();
        } finally {
            conn.disconnect();
        }
    }

    // GeneralsX @feature ChatGPT 10/10/2026 Count real compressed HTTP bytes.
    /** Inflate and verify each archive before promoting the .part file. */
    private static void downloadEngineFile(String url, long size, String sha256, File out,
                                           ProgressListener listener, String libName,
                                           int fileIndex) throws Exception {
        File parent = out.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("cannot create " + parent);
        }
        File tmp = new File(out.getPath() + ".part");
        HttpURLConnection conn = open(url);
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        long written = 0;
        final long wireSize = conn.getContentLengthLong();
        report(listener, PROGRESS_DOWNLOADING, libName, fileIndex, ENGINE_LIBS.length, 0, wireSize);
        try {
            try (InputStream raw = new FilterInputStream(conn.getInputStream()) {
                    private long received;
                    private long lastReported;
                    private void count(int n) {
                        if (n <= 0) return;
                        received += n;
                        if (received - lastReported >= 131072
                                || (wireSize > 0 && received >= wireSize)) {
                            lastReported = received;
                            report(listener, PROGRESS_DOWNLOADING, libName, fileIndex,
                                   ENGINE_LIBS.length, received, wireSize);
                        }
                    }
                    @Override public int read(byte[] b, int offset, int len) throws IOException {
                        int n = in.read(b, offset, len);
                        count(n);
                        return n;
                    }
                    @Override public int read() throws IOException {
                        int value = in.read();
                        if (value >= 0) count(1);
                        return value;
                    }
                 };
                 InputStream in = url.endsWith(".gz") ? new GZIPInputStream(raw, 65536) : raw;
                 OutputStream os = new FileOutputStream(tmp)) {
                byte[] buf = new byte[65536];
                int n;
                while ((n = in.read(buf)) > 0) {
                    os.write(buf, 0, n);
                    digest.update(buf, 0, n);
                    written += n;
                    if (size > 0 && written > size) {
                        throw new IOException("engine file larger than the manifest says");
                    }
                }
            }
            report(listener, PROGRESS_VERIFYING, libName, fileIndex, ENGINE_LIBS.length,
                   written, size);
            String got = hex(digest.digest());
            if ((size > 0 && written != size) || !got.equalsIgnoreCase(sha256)) {
                throw new IOException("engine file does not match the signed manifest: " + out.getName());
            }
            if (out.exists() && !out.delete()) {
                throw new IOException("cannot replace " + out);
            }
            if (!tmp.renameTo(out)) {
                throw new IOException("cannot move " + tmp + " to " + out);
            }
        } catch (Exception e) {
            tmp.delete();
            throw e;
        } finally {
            conn.disconnect();
        }
    }

    private static HttpURLConnection open(String url) throws IOException {
        HttpURLConnection conn = (HttpURLConnection) new URL(url).openConnection();
        conn.setConnectTimeout(15000);
        conn.setReadTimeout(60000);
        conn.setUseCaches(false);
        int status = conn.getResponseCode();
        if (status < 200 || status >= 300) {
            conn.disconnect();
            throw new IOException("HTTP " + status + " for " + url);
        }
        return conn;
    }

    static String sha256(File file) throws IOException {
        try (InputStream in = new FileInputStream(file)) {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) {
                digest.update(buf, 0, n);
            }
            return hex(digest.digest());
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    private static String hex(byte[] bytes) {
        StringBuilder sb = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) {
            sb.append(String.format(java.util.Locale.ROOT, "%02x", b & 0xff));
        }
        return sb.toString();
    }

    // ---------------------------------------------------------------------------------------
    // Small file helpers

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static String readText(File file) {
        try (InputStream in = new FileInputStream(file)) {
            return new String(readAll(in), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    private static int readInt(File file) {
        try {
            return file.isFile() ? Integer.parseInt(readText(file).trim()) : 0;
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private static void writeText(File file, String text) {
        try {
            writeBytes(file, text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w(TAG, "cannot write " + file, e);
        }
    }

    private static void writeBytes(File file, byte[] bytes) throws IOException {
        File parent = file.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("cannot create " + parent);
        }
        File tmp = new File(file.getPath() + ".tmp");
        try (OutputStream out = new FileOutputStream(tmp)) {
            out.write(bytes);
        }
        if (!tmp.renameTo(file)) {
            file.delete();
            if (!tmp.renameTo(file)) {
                throw new IOException("cannot write " + file);
            }
        }
    }
}
