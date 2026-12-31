/* 1.2.8 (report S7FBMW): the Scenario Editor on screen silences the game with the game's own fade, never with the mute in
 * Windows' volume mixer, which Windows keeps for the next start. Runs the shipped ma2_scenario_audio.cpp, asks Windows for
 * this program's own mute, and checks that a mute left behind by 1.2.7 is taken away. Plays nothing. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <cstdint>
#include <cstdio>

extern "C" void ma2_scn_audio_mute_process(int mute);
extern "C" void ma2_scn_audio_unmute(void);
extern "C" int ma2_pc_ini_get_int(const char *, const char *, int fallback) { return fallback; }
extern "C" const uint8_t *ma2_scn_clip(uint32_t, uint32_t *) { return nullptr; }
static int g_editor = -1;
extern "C" void mcpx_apu_set_editor(int on_screen) { g_editor = on_screen; }

static int g_checks, g_failed;
static void check(bool ok, const char *what)
{
    g_checks++;
    if (!ok) { g_failed++; printf("FAIL %s\n", what); }
}

/* this program's own mute on the output in use: 1, 0, or -1 with no output. set 0 or 1: sets it first */
static int own_mute(int set)
{
    IMMDeviceEnumerator *en = nullptr; IMMDevice *dev = nullptr; IAudioSessionManager *mgr = nullptr; ISimpleAudioVolume *v = nullptr;
    BOOL muted = FALSE; int r = -1;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en)) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, (void **)&mgr)) &&
        SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &v))) {
        if (set >= 0) v->SetMute(set, nullptr);
        if (SUCCEEDED(v->GetMute(&muted))) r = muted ? 1 : 0;
    }
    if (v) v->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    return r;
}

int main(void)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int out = own_mute(0);

    ma2_scn_audio_mute_process(1);
    check(g_editor == 1, "the editor comes on screen: the game's own output fades");
    if (out >= 0) check(own_mute(-1) == 0, "... and Windows' volume mixer does not mute the game");
    ma2_scn_audio_mute_process(0);
    check(g_editor == 0, "back in the game: the output comes back");

    if (out >= 0) {
        check(own_mute(1) == 1, "a mute left behind by 1.2.7");
        ma2_scn_audio_unmute();
        int left = 1;
        for (int i = 0; i < 100 && left == 1; i++) { Sleep(30); left = own_mute(-1); }
        check(left == 0, "... is taken away");
        own_mute(0);
    } else puts("no sound output on this PC: the Windows part was not run");
    printf("editor_sound_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
