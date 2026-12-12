# OTA delivery audit — 2026-12-12

Question: why did engine 3687 and later updates not reach the owner's Samsung Galaxy A56
(SM-A566B, Exynos 1580, Android 16)? Everything below was measured from this session against
production (raw.githubusercontent.com, the GitHub REST API, the released APK assets); nothing is
inferred from the repository being public.

## Production state, independently verified

| Check | Result |
|---|---|
| `updates` branch head | `cd74ff6c` "update: publish verified signed manifest", 2026-11-06 23:00:45Z |
| Live `manifest.json` | HTTP 200, 3085 bytes (gzip on the wire, decoded transparently), `max-age=300` |
| Live `manifest.json.sig` | HTTP 200, 97 bytes |
| Channel / schema | `koreazolfakar-droid/mobile-v4/v1` / 1 — equal to `UpdateTrust.CHANNEL` |
| Serial | **34**; history of `manifest.json` on `updates` is 1 → 34 with no gap and no decrease (34 commits) |
| Signature | `openssl dgst -sha256 -verify android/app/src/main/assets/update-public.pem` → Verified OK; the launcher's own `UpdateTrust.verify()` (compiled from source) → true, a one-bit change → false; the repository verifier `update-artifacts.verify_manifest` → pass |
| Engine | seq **3687**, source `28986238b1bdda2360ce3d901366af14b22fd083` (`git rev-list --count` = 3687 on full history) |
| `libmain.so` (30 Hz) | `…/updates/engine/3687/libmain.so.gz` HTTP 200, 18 391 458 B, `application/octet-stream`, no Content-Encoding; inflated 42 355 968 B, SHA-256 `f099230c…14b9c5` = manifest; ELF64 AArch64; native source/sequence stamp matches |
| `libmain60.so` (60 Hz) | `…/updates/engine/3687/libmain60.so.gz` HTTP 200, 18 394 331 B; inflated 42 356 176 B, SHA-256 `87b769d6…d9456c` = manifest; native stamp matches |
| `requires_libs` (15 libraries) | identical, byte for byte, to the native libraries of every released channel APK: bootstrap 1.4.3, 1.4.6, 1.4.7, 1.4.8, 1.4.9, 1.4.10, 1.4.11, 1.4.12 |
| Bundled engine of those APKs | `assets/engine_build.txt` = 3333 < 3687, so the launcher offers 3687 |
| APK identity | all are `com.generalsx.zerohour`, one signing certificate (v2 `644a3b0f…`), versionCode 10403–10412 |

The server side of engine 3687 is valid and downloadable. Nothing in the manifest, signature,
hashes, sizes, URLs or library requirements stops a channel APK from installing it.

## What did stop delivery

1. **Nothing has been published since 2026-11-06.** Signing is done only inside GitHub Actions, from
   the repository secret `UPDATE_SIGNING_KEY` (by design `setup-update-key.sh` keeps no other copy).
   Actions is disabled for the repository: `POST …/actions/workflows/build-android.yml/dispatches`
   returns HTTP 422 "Actions has been disabled for this repository"; the last run of any workflow is
   2026-11-07T01:43:58Z. Every change merged to `dev/mobile-v4` afterwards (the low-spin pacer of
   PR #48, engine 3693 at the branch head) was never built for the channel, signed or published.
   "Subsequent updates" do not exist on the server, so no phone could receive them. Making the
   repository public changes none of this.
2. **APKs outside the channel never ask this server.** The APKs committed in `apk/`
   (`dev/mobile-v4`: `GeneralsXZH-android-v1.4.0.apk`, `GeneralsZH-ModLocalization-debug.apk`;
   `main`: `GeneralsXZH-android-textsize2.apk`) and the release `engine-3333-debug` have no
   `update-public.pem` and point at `https://raw.githubusercontent.com/MYSOREZ/GeneralsZH-Android-Port/updates/`
   (live there: serial 33, engine 3278). A phone running one of them gets nothing from this
   repository, whatever is published. That needs one APK install (below).
3. **The launcher can silently drop an engine for good.** `noteEngineBoot()` marks an updated
   engine bad when two starts in a row do not reach `MainMenuInit()` (a crash, or the app killed
   while loading), and `applyEngine()` then skipped that exact sequence forever. The Updates card
   showed "Engine: built-in, build 3333" and "Everything is up to date", and the reason was written
   only to logcat, which a player cannot read. A newer sequence is not blocked, so the next published
   engine would be tried again.

Which of 2 and 3 applies to the A56 cannot be decided from here (no device attached). The Updates
card tells them apart: "built-in, build 3333" plus a channel APK (1.4.3–1.4.12) means 3; any
1.3.x/1.4.0 APK means 2; "updated, build 3687" means it did arrive.

## Changes in this branch

- `UpdateManager`: every decision (check result with serial/offered/bundled/active/disabled,
  library mismatch with the library's name, install, each updated-engine start, switch-off) is
  appended to `files/update/update.log` (64 KB, one `.prev`). A switched-off engine is reported
  (`engineDisabled`) instead of "up to date", and the **Check for updates** button re-arms it for two
  more starts (`engineRetried`); the silent start-up check never does.
- `GeneralsZHActivity`: a failed `System.load` of an updated engine is logged there too.
- `SetupActivity`: the two new outcomes are shown on the Updates card and as a toast; new strings
  `setup_updates_engine_disabled` / `setup_updates_engine_retry` in all 13 launcher languages.
- `LogViewerActivity`: Share now includes `update.log` and `update.log.prev`.
- `scripts/qa/test-own-update-channel.py`: guards for the above.

These are launcher (Java) changes: they reach a phone only with a new APK. They are not needed for
an on-channel phone to receive the next engine.

## Validation run

- `test-own-update-channel.py`: 23/23 PASS, including the real Engine 3333 APK fixture (full history,
  provenance, both native stamps, APK publisher) and the production `UpdateTrust` JVM checks.
- Launcher Java type-checked against the Android 15 framework (Robolectric android-all) and SDL
  3.4.2's Java: no new compile errors against `dev/mobile-v4` (androidx/material classes are
  unavailable here and fail identically before and after); an injected error in each changed file
  is caught.
- All `scripts/qa/test-*.py` host tests: see the diary entry for the run.
- Not possible here: an AArch64 engine build (Actions disabled, Android NDK host blocked), an APK
  build (Android SDK host blocked), a device run.

## To publish (serial 35)

1. Owner: Settings → Actions → General → allow actions; confirm `UPDATE_SIGNING_KEY` still exists
   (do not replace it).
2. Build both engines from the chosen `dev/mobile-v4` commit through the existing engine-only
   workflow, merge, and publish with a one-shot workflow modelled on `publish-audio-engine-3687.yml`
   (prior serial 34 / seq 3687 / source `28986238…`, new serial 35). The new sequence (≥ 3693) is
   offered even where 3687 was switched off.
3. Verify the live manifest, signature, both downloads and native stamps exactly as above.
