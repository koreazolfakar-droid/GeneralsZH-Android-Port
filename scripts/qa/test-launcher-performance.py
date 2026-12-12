#!/usr/bin/env python3
"""Host tests of the launcher's Performance page and pre-launch check; no Android build.

Compiles the real DeviceProfile, OptionsIni and Preflight sources against the stubs in
scripts/qa/launcher/stubs (only the few Android calls they make) and runs
scripts/qa/launcher/LauncherPerformanceTest.java. Then checks the wiring a host JVM cannot run:
the engine and launcher agree on the Options.ini keys, every launcher string is in every locale,
and the pre-launch check is reached from the Play button.
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
JAVA = ROOT / 'android/app/src/main/java/com/generalsx/zerohour'
RES = ROOT / 'android/app/src/main/res'
QA = ROOT / 'scripts/qa/launcher'


def jvm_checks():
    if not shutil.which('javac'):
        print('NOT TESTED locally: launcher JVM checks (javac absent)')
        return
    with tempfile.TemporaryDirectory(prefix='gx-launcher-test-') as temp:
        d = Path(temp)
        # R.string ids Preflight refers to; the values only have to be distinct.
        names = sorted(set(re.findall(r'R\.string\.(\w+)', (JAVA / 'Preflight.java').read_text())))
        r = d / 'src/com/generalsx/zerohour/R.java'
        r.parent.mkdir(parents=True)
        r.write_text('package com.generalsx.zerohour;\nfinal class R {\n static final class string {\n'
                     + ''.join(f'  static final int {n} = {0x7f000001 + i};\n' for i, n in enumerate(names))
                     + ' }\n}\n')
        sources = [str(r), str(JAVA / 'DeviceProfile.java'), str(JAVA / 'OptionsIni.java'),
                   str(JAVA / 'Preflight.java'), str(QA / 'LauncherPerformanceTest.java')]
        sources += [str(p) for p in sorted((QA / 'stubs').rglob('*.java'))]
        classes = d / 'classes'
        classes.mkdir()
        subprocess.run(['javac', '-encoding', 'UTF-8', '-d', str(classes)] + sources, check=True)
        work = d / 'work'
        work.mkdir()
        result = subprocess.run(['java', '-cp', str(classes), 'com.generalsx.zerohour.LauncherPerformanceTest',
                                 str(work)], capture_output=True, text=True)
        print(result.stdout.strip())
        if result.returncode != 0:
            print(result.stderr.strip())
            sys.exit('launcher JVM checks failed')


def wiring_checks():
    main = (ROOT / 'GeneralsMD/Code/Main/SDL3Main.cpp').read_text()
    for key, env in (('GXPowerMode', 'GX_POWER_MODE'), ('GXDynamicResolution', 'GX_DYNRES'),
                     ('GXUpscale', 'GX_UPSCALE')):
        assert f'key == "{key}"' in main and f'"{env}"' in main, key
        assert f'"{key}"' in (JAVA / 'PerformancePage.java').read_text() + (JAVA / 'SetupActivity.java').read_text() \
            + (JAVA / 'DeviceProfile.java').read_text(), key
    print('PASS launcher and engine agree on GXPowerMode / GXDynamicResolution / GXUpscale')

    engine = (ROOT / 'GeneralsMD/Code/GameEngineDevice/Source/SDL3GameEngine.cpp').read_text()
    session = (JAVA / 'GamePerformanceSession.java').read_text()
    assert 'getenv("GX_SYSTEM_POWER_MODE")' in engine and '"GX_SYSTEM_POWER_MODE"' in session
    activity = (JAVA / 'GeneralsZHActivity.java').read_text()
    assert activity.index('GamePerformanceSession.prepare(') < activity.index('super.onCreate(savedInstanceState)')
    print('PASS the system game mode reaches the engine before SDL loads it')

    setup = (JAVA / 'SetupActivity.java').read_text()
    launch = setup[setup.index('void onLaunchGame('):]
    launch = launch[:launch.index('\n    }\n') + 6]
    assert 'Preflight.run(' in launch and 'startGameActivity()' in launch
    assert 'Level.BLOCK' in launch
    print('PASS the Play button runs the pre-launch check')

    manifest = (ROOT / 'android/app/src/main/AndroidManifest.xml').read_text()
    config = (RES / 'xml/game_mode_config.xml').read_text()
    assert 'android.game_mode_config' in manifest and '@xml/game_mode_config' in manifest
    assert 'android:supportsPerformanceGameMode="true"' in config and 'android:supportsBatteryGameMode="true"' in config
    assert 'android:allowGameDownscaling="false"' in config and 'android:allowGameFpsOverride="false"' in config
    print('PASS game mode config declares performance/battery and refuses system downscaling and FPS override')


def locale_checks():
    def names(path):
        return set(re.findall(r'<string name="([^"]+)"', path.read_text(encoding='utf-8')))
    base = names(RES / 'values/strings.xml')
    locales = sorted(p for p in RES.glob('values-*/strings.xml'))
    assert len(locales) >= 12, locales
    for p in locales:
        n = names(p)
        assert n == base, f'{p.parent.name}: missing {sorted(base - n)[:5]} extra {sorted(n - base)[:5]}'
    fmt = re.compile(r'%(\d+\$)?[-#+ 0,(]*\d*(?:\.\d+)?[sdf%]')
    texts = {}
    for p in [RES / 'values/strings.xml'] + locales:
        texts[p.parent.name] = dict(re.findall(r'<string name="([^"]+)"[^>]*>(.*?)</string>',
                                               p.read_text(encoding='utf-8'), re.S))
    for loc, t in texts.items():
        for k, v in t.items():
            if k.startswith(('perf_', 'preflight_', 'launcher_ready_', 'mods_', 'nav_tab_performance')):
                want = sorted(m.group(0) for m in fmt.finditer(texts['values'][k]))
                got = sorted(m.group(0) for m in fmt.finditer(v))
                assert want == got, f'{loc}/{k}: {got} != {want}'
    print(f'PASS {len(locales) + 1} locales carry the same {len(base)} strings with matching format arguments')


jvm_checks()
wiring_checks()
locale_checks()
print('ALL PASS')
