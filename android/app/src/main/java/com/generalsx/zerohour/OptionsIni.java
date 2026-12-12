package com.generalsx.zerohour;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * The game's Options.ini, read and changed in one place.
 *
 * GeneralsX @refactor Claude 12/12/2026 Four settings each carried their own copy of
 * "read the file, seed it from DefaultOptions.ini when new, put one key, write it back", and every
 * copy had the same two faults:
 *
 *  - the write truncated the file and wrote it in place, so a process killed mid-write (low memory,
 *    a crash, a swipe from recents) left the game a half-written Options.ini;
 *  - the read kept only well-formed "key = value" lines with a non-empty value and the rewrite
 *    wrote back only those, silently deleting any key the game had saved empty.
 *
 * Here every line the file holds is kept verbatim except the keys being changed, which are
 * replaced where they stand (or appended), and the result is written to a temporary file in the
 * same folder and renamed over the original, so the game reads either the old file or the new one.
 * The format is UserPreferences::load()'s: "key = value" lines, the last occurrence of a key wins.
 */
final class OptionsIni {
    private OptionsIni() {}

    /** The Options.ini the game reads (SDL3Main.cpp, GENERALSX_USERDATA_DIR). */
    static File file() {
        return new File(DataPackInstaller.userDataDir(), "Options.ini");
    }

    /** Every key's last value; empty values are kept as empty strings. */
    static Map<String, String> read(File file) {
        LinkedHashMap<String, String> result = new LinkedHashMap<>();
        for (String line : lines(file)) {
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String key = line.substring(0, eq).trim();
            if (!key.isEmpty()) result.put(key, line.substring(eq + 1).trim());
        }
        return result;
    }

    static Map<String, String> read() {
        return read(file());
    }

    /** One key's value, or null when the file does not set it (or sets it empty). */
    static String get(String key) {
        String value = read().get(key);
        return value == null || value.isEmpty() ? null : value;
    }

    /**
     * Sets (non-null value) or removes (null value) each key, keeping every other line as it is.
     * A file that does not exist yet starts from the game folder's DefaultOptions.ini, as the
     * engine itself would: SDL3Main.cpp seeds Options.ini only when there is none, so a bare file
     * written here first would cost the player those defaults for good.
     */
    static void update(File defaults, Map<String, String> changes) throws IOException {
        update(file(), defaults, changes);
    }

    /** update() on an explicit file; scripts/qa/test-launcher-performance.py drives this one. */
    static void update(File target, File defaults, Map<String, String> changes) throws IOException {
        List<String> source = target.isFile() ? lines(target) : lines(defaults);
        List<String> out = new ArrayList<>(source.size() + changes.size());
        LinkedHashMap<String, String> pending = new LinkedHashMap<>(changes);
        for (String line : source) {
            int eq = line.indexOf('=');
            String key = eq > 0 ? line.substring(0, eq).trim() : "";
            if (!key.isEmpty() && changes.containsKey(key)) {
                String value = pending.remove(key);
                // The first occurrence carries the new value; later duplicates are dropped, so
                // "last occurrence wins" cannot resurrect the old one.
                if (value != null) out.add(key + " = " + value);
                continue;
            }
            out.add(line);
        }
        for (Map.Entry<String, String> e : pending.entrySet()) {
            if (e.getValue() != null) out.add(e.getKey() + " = " + e.getValue());
        }
        writeAtomically(target, out);
    }

    static void put(File defaults, String key, String value) throws IOException {
        LinkedHashMap<String, String> change = new LinkedHashMap<>();
        change.put(key, value);
        update(defaults, change);
    }

    private static List<String> lines(File file) {
        List<String> result = new ArrayList<>();
        if (file == null || !file.isFile()) return result;
        try (BufferedReader r = new BufferedReader(new InputStreamReader(
                new FileInputStream(file), StandardCharsets.ISO_8859_1))) {
            String line;
            while ((line = r.readLine()) != null) result.add(line);
        } catch (IOException e) {
            // Unreadable counts as empty: the caller falls back to defaults.
            result.clear();
        }
        return result;
    }

    // ISO-8859-1 both ways: the engine reads bytes, and this round-trips any byte unchanged.
    private static void writeAtomically(File target, List<String> lines) throws IOException {
        File dir = target.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("cannot create " + dir);
        }
        File tmp = new File(dir, target.getName() + ".tmp");
        try (FileOutputStream fos = new FileOutputStream(tmp, false);
             Writer w = new OutputStreamWriter(fos, StandardCharsets.ISO_8859_1)) {
            for (String line : lines) {
                w.write(line);
                w.write('\n');
            }
            w.flush();
            fos.getFD().sync();
        }
        if (!tmp.renameTo(target)) {
            // Some shared-storage providers refuse to rename over an existing file.
            if (!target.delete() || !tmp.renameTo(target)) {
                tmp.delete();
                throw new IOException("cannot replace " + target);
            }
        }
    }
}
