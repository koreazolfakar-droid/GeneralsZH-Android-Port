#!/usr/bin/env python3
"""Run the production FramePacer limit selection for LAN, online, skirmish and shell."""
# GeneralsX @test Android port 25/12/2026 LAN games must not render uncapped on Android.
import importlib.util, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('gles', ROOT / 'scripts/qa/test-gles-upload-regressions.py')
gles = importlib.util.module_from_spec(spec); spec.loader.exec_module(gles)
source = (ROOT / 'Core/GameEngine/Source/Common/FramePacer.cpp').read_text()
engine = (ROOT / 'GeneralsMD/Code/GameEngineDevice/Source/SDL3GameEngine.cpp').read_text()

code = r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
using Int=int; using Bool=bool; using UnsignedInt=unsigned;
namespace RenderFpsPreset { enum { UncappedFpsValue=1000000 }; }
struct View { int multiplier=1; int getTimeMultiplier(){return multiplier;} } view, *TheTacticalView=&view;
struct Script { bool fast=false; bool isTimeFast(){return fast;} } script, *TheScriptEngine=&script;
struct Logic { bool lan=false,replay=false; bool isInLanGame(){return lan;} bool isGamePaused(){return false;} bool isInReplayGame(){return replay;} } logic, *TheGameLogic=&logic;
struct Global { bool m_useFpsLimit=true, m_TiVOFastMode=false; } global, *TheGlobalData=&global;
struct Net {} net, *TheNetwork=nullptr;
struct FramePacer {
 bool m_enableFpsLimit=true; int m_maxFPS=60;
 Bool isFramesPerSecondLimitEnabled() const {return m_enableFpsLimit;}
 Int getFramesPerSecondLimit() const {return m_maxFPS;}
 Bool isActualFramesPerSecondLimitEnabled() const;
 Int getActualFramesPerSecondLimit() const;
};
''' + gles.extract(source, 'Bool FramePacer::isActualFramesPerSecondLimitEnabled() const') + '\n' \
    + (gles.extract(source, 'static Int getLanRenderFpsLimit()') + '\n' if 'static Int getLanRenderFpsLimit()' in source else '') \
    + gles.extract(source, 'Int FramePacer::getActualFramesPerSecondLimit() const') + r'''
#include <cstdint>
struct ANativeWindow{} nativeWindow; struct SDL_Window{} window; FramePacer*TheFramePacer=nullptr;
static float requested=0; static int32_t setRate(ANativeWindow*,float rate,int8_t){requested=rate;return 0;}
#define RTLD_NOW 0
#define RTLD_NOLOAD 0
#define SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER ""
static void*dlopen(const char*,int){return &nativeWindow;} static void*dlsym(void*,const char*){return (void*)&setRate;}
static int SDL_GetWindowProperties(SDL_Window*){return 0;} static void*SDL_GetPointerProperty(int,const char*,void*){return &nativeWindow;}
''' + gles.extract(engine, 'static void gxRequestSurfaceFrameRate(SDL_Window *window)') + r'''
int main(){
 FramePacer p; TheFramePacer=&p;
 gxRequestSurfaceFrameRate(&window); assert(requested==60);
 assert(p.getActualFramesPerSecondLimit()==60);                 // shell, skirmish: unchanged
 global.m_useFpsLimit=false;                                    // what LANAPI::OnGameStart sets
 assert(p.getActualFramesPerSecondLimit()==1000000);            // no network game yet
 TheNetwork=&net;
 assert(p.getActualFramesPerSecondLimit()==1000000);            // GeneralsOnline choice is the player's
 logic.lan=true;
#ifdef __ANDROID__
 // Above the 60 Hz lockstep rate: one tick per rendered frame, so spare frames must exist to
 // recover a tick after a slow frame. An exact 60 cap would permanently lose it.
 assert(p.getActualFramesPerSecondLimit()==65);
#else
 assert(p.getActualFramesPerSecondLimit()==1000000);            // desktop unchanged
#endif
 // The screen keeps its fastest mode in LAN games: asking for 65 could select a 60 Hz one.
 gxRequestSurfaceFrameRate(&window); assert(requested==480);
 // Vsync and the load governor read this one; it must not start claiming a player-set limit.
 assert(!p.isActualFramesPerSecondLimitEnabled());
 TheNetwork=nullptr;                                            // match over: nothing to restore
 assert(p.getActualFramesPerSecondLimit()==1000000 && p.getFramesPerSecondLimit()==60);
 logic.lan=false; global.m_useFpsLimit=true;
 assert(p.getActualFramesPerSecondLimit()==60);
 gxRequestSurfaceFrameRate(&window); assert(requested==60);
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.cpp').write_text(code)
    for define in ([], ['-D__ANDROID__=1']):
        subprocess.run(['g++', '-std=c++17', '-Wall', '-fsanitize=undefined', *define, d + '/t.cpp', '-o', d + '/t'], check=True)
        subprocess.run([d + '/t'], check=True)
print('PASS: LAN render cap on Android only; online, skirmish, desktop and shell limits and display mode unchanged')
