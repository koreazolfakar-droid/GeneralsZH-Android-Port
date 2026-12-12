#!/usr/bin/env python3
"""Run the engine's resume-time immersive request against a fake JVM.

Covers SDL3GameEngine.cpp's reassertImmersiveMode() and the event that calls it: on every
return of window focus the engine must ask SDLActivity.setWindowStyle(true) again, because
the patched SDLActivity deliberately does not re-hide the system bars while focus is away
(android/patches/sdl-android-gesture-nav-back.patch) and SDL itself requests immersive mode
only once, at window creation. Without it the navigation bar stays over the bottom of the
game after the player leaves and comes back.

The host fixture does not validate Android, SDLActivity or a physical device.
"""
# GeneralsX @bugfix Claude 12/12/2026 Keep the full screen after leaving and returning.
import argparse
import glob
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PATH = 'GeneralsMD/Code/GameEngineDevice/Source/SDL3GameEngine.cpp'
PATCH = 'android/patches/sdl-android-gesture-nav-back.patch'


def extract(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def case_block(source, label):
    start = source.index('case ' + label + ':', source.index('void SDL3GameEngine::pollSDL3Events('))
    return source[start:source.index('break;', start)]


def jni_include():
    homes = [os.environ.get('JAVA_HOME', '')] + sorted(glob.glob('/usr/lib/jvm/*'))
    homes += [os.environ[k] for k in sorted(os.environ) if k.startswith('JAVA_HOME_')]
    for home in homes:
        if home and (Path(home) / 'include/jni.h').is_file():
            return Path(home) / 'include'
    raise SystemExit('FAIL: no JDK jni.h found (set JAVA_HOME); the fixture compiles against the real JNI header')


FIXTURE = r'''
#include <jni.h>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
typedef unsigned long long Uint64;

static bool haveJvm = true, haveMethod = true, throws = false, pending = false;
static int staticCalls = 0, lastArg = -1, deletes = 0, clears = 0;
static std::string lookedUp;
static int activityToken, classToken;

static jclass JNICALL getObjectClass(JNIEnv*, jobject) { return reinterpret_cast<jclass>(&classToken); }
static jmethodID JNICALL getStaticMethodID(JNIEnv*, jclass c, const char* n, const char* s)
{
	assert(c == reinterpret_cast<jclass>(&classToken));
	lookedUp = std::string(n) + s;
	if (!haveMethod) { pending = true; return nullptr; }
	return reinterpret_cast<jmethodID>(&classToken);
}
static void JNICALL callStaticVoidMethodV(JNIEnv*, jclass c, jmethodID, va_list args)
{
	assert(c == reinterpret_cast<jclass>(&classToken));
	++staticCalls;
	lastArg = va_arg(args, int);
	if (throws) pending = true;
}
static jboolean JNICALL exceptionCheck(JNIEnv*) { return pending ? JNI_TRUE : JNI_FALSE; }
static void JNICALL exceptionClear(JNIEnv*) { pending = false; ++clears; }
static void JNICALL deleteLocalRef(JNIEnv*, jobject) { ++deletes; }

static JNINativeInterface_ table;
static JNIEnv env;
static void* SDL_GetAndroidJNIEnv() { return haveJvm ? &env : nullptr; }
static void* SDL_GetAndroidActivity() { return haveJvm ? &activityToken : nullptr; }
static Uint64 SDL_GetTicks() { return 1234; }
'''

MAIN = r'''
static void reset() { staticCalls = 0; lastArg = -1; deletes = 0; clears = 0; pending = false; lookedUp.clear(); }
int main()
{
	std::memset(&table, 0, sizeof(table));
	table.GetObjectClass = getObjectClass;
	table.GetStaticMethodID = getStaticMethodID;
	table.CallStaticVoidMethodV = callStaticVoidMethodV;
	table.ExceptionCheck = exceptionCheck;
	table.ExceptionClear = exceptionClear;
	table.DeleteLocalRef = deleteLocalRef;
	env.functions = &table;

	reset(); reassertImmersiveMode();
	assert(lookedUp == "setWindowStyle(Z)V");
	assert(staticCalls == 1 && lastArg == JNI_TRUE);
	assert(deletes == 2 && clears == 0 && !pending);
	std::puts("PASS: focus return calls SDLActivity.setWindowStyle(true) and frees both local references");

	reset(); haveJvm = false; reassertImmersiveMode();
	assert(staticCalls == 0 && deletes == 0);
	haveJvm = true;
	std::puts("PASS: no JVM attached is a no-op");

	reset(); haveMethod = false; reassertImmersiveMode();
	assert(staticCalls == 0 && clears == 1 && !pending && deletes == 2);
	haveMethod = true;
	std::puts("PASS: a launcher without setWindowStyle leaves no pending Java exception");

	reset(); throws = true; reassertImmersiveMode();
	assert(staticCalls == 1 && clears == 1 && !pending && deletes == 2);
	throws = false;
	std::puts("PASS: an exception from setWindowStyle is cleared, not left for the next JNI call");
	return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-ref')
    args = parser.parse_args()
    source = (subprocess.check_output(['git', 'show', args.source_ref + ':' + PATH], cwd=ROOT, text=True)
              if args.source_ref else (ROOT / PATH).read_text())

    focus = case_block(source, 'SDL_EVENT_WINDOW_FOCUS_GAINED')
    if 'reassertImmersiveMode()' not in focus:
        raise SystemExit('FAIL: SDL_EVENT_WINDOW_FOCUS_GAINED does not request immersive mode again')
    print('PASS: SDL_EVENT_WINDOW_FOCUS_GAINED requests immersive mode again')

    # The reason the engine must do this: the launcher's re-hide is gated on focus.
    patch = (ROOT / PATCH).read_text()
    if 'SDLActivity.mHasFocus && needsRehide' not in patch or 'public static void setWindowStyle' in patch:
        raise SystemExit('FAIL: ' + PATCH + ' changed; re-check whether the engine still needs to re-request immersive mode')
    print('PASS: the launcher still re-hides only while focused and leaves setWindowStyle as SDL ships it')

    code = FIXTURE + extract(source, 'static void reassertImmersiveMode()') + MAIN
    with tempfile.TemporaryDirectory() as tmp:
        cpp, exe = Path(tmp) / 'immersive.cpp', Path(tmp) / 'immersive'
        cpp.write_text(code)
        include = jni_include()
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(include),
                        '-I', str(include / 'linux'), str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print('ALL PASS: test-android-resume-immersive')


if __name__ == '__main__':
    main()
