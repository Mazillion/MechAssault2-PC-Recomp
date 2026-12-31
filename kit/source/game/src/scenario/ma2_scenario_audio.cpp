// Imported audio clips for custom scenarios (see ma2_scenario.c, SPEC.md [Audio]).
//
// A scenario's MAActionSound (CueEvent, object +0x68) or MAActionPlayVoice (CueID, +0x78) may name
// one of its own clips: cue 0x5C100000 + slot*0x1000 + n after ma2_scenario.c made the ids global.
// The retail cue lookup leaves such actions without a resolved cue, so their Execute returns
// early; the hooks at the top of both Execute functions (recomp_0033.c / recomp_0042.c) hand the
// id here first. Clips play as 2D dialogue on a host XAudio2 voice at the [Audio] Volume setting.
// RECOMP_AUDIO_SILENT=1 (tests) or [Audio] Enabled=0 mutes them.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xaudio2.h>
#include <mutex>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cstdint>

extern "C" int ma2_pc_ini_get_int(const char *section, const char *key, int fallback);
extern "C" const uint8_t *ma2_scn_clip(uint32_t cue, uint32_t *size);   // ma2_scenario.c

namespace {
std::mutex g_lock;
IXAudio2 *g_xa;
IXAudio2MasteringVoice *g_master;
bool g_failed;
bool g_editor;   // 1.2.8: the Scenario Editor is on screen, clips play at volume 0
struct Playing { IXAudio2SourceVoice *voice; uint32_t cue; };
std::vector<Playing> g_playing;

bool audio_init()
{
    if (g_xa) return true;
    if (g_failed) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(XAudio2Create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) ||
        FAILED(g_xa->CreateMasteringVoice(&g_master))) {
        if (g_xa) { g_xa->Release(); g_xa = nullptr; }
        g_failed = true;
        fprintf(stderr, "[SCENARIO] audio: XAudio2 unavailable, clips muted\n");
        return false;
    }
    return true;
}

void reap()
{
    for (size_t i = 0; i < g_playing.size();) {
        XAUDIO2_VOICE_STATE st{};
        g_playing[i].voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        if (!st.BuffersQueued) { g_playing[i].voice->DestroyVoice(); g_playing.erase(g_playing.begin() + i); }
        else i++;
    }
}

// RIFF/WAVE, PCM 16-bit (8-bit and IEEE float accepted too).
bool parse_wav(const uint8_t *p, uint32_t n, WAVEFORMATEX *fmt, const uint8_t **data, uint32_t *bytes)
{
    if (n < 12 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4)) return false;
    bool have_fmt = false; *data = nullptr;
    for (uint32_t pos = 12; pos + 8 <= n;) {
        uint32_t len; memcpy(&len, p + pos + 4, 4);
        const uint8_t *body = p + pos + 8;
        if (pos + 8ull + len > n) len = n - pos - 8;
        if (!memcmp(p + pos, "fmt ", 4) && len >= 16) {
            memset(fmt, 0, sizeof(*fmt));
            memcpy(fmt, body, 16);
            if (fmt->wFormatTag == 0xFFFE && len >= 26) fmt->wFormatTag = (WORD)(body[24] | (body[25] << 8)); // WAVE_FORMAT_EXTENSIBLE
            fmt->cbSize = 0;
            have_fmt = true;
        } else if (!memcmp(p + pos, "data", 4)) {
            *data = body; *bytes = len;
        }
        pos += 8 + len + (len & 1);
    }
    return have_fmt && *data && (fmt->wFormatTag == WAVE_FORMAT_PCM || fmt->wFormatTag == 3) &&
           fmt->nChannels >= 1 && fmt->nChannels <= 2 && fmt->nSamplesPerSec >= 8000 && fmt->nSamplesPerSec <= 96000;
}
}  // namespace

extern "C" int ma2_scn_audio_play(uint32_t cue)
{
    uint32_t size = 0;
    const uint8_t *clip = ma2_scn_clip(cue, &size);
    if (!clip) return 0;
    const char *silent = getenv("RECOMP_AUDIO_SILENT");
    if ((silent && *silent && strcmp(silent, "0")) || !ma2_pc_ini_get_int("Audio", "Enabled", 1)) {
        fprintf(stderr, "[SCENARIO] clip %08X (%u bytes) muted by settings\n", cue, size);
        return 1;
    }
    WAVEFORMATEX fmt; const uint8_t *pcm; uint32_t bytes;
    if (!parse_wav(clip, size, &fmt, &pcm, &bytes)) {
        fprintf(stderr, "[SCENARIO] clip %08X: not a PCM WAV\n", cue);
        return 1;
    }
    std::lock_guard<std::mutex> guard(g_lock);
    if (!audio_init()) return 1;
    reap();
    IXAudio2SourceVoice *voice = nullptr;
    if (FAILED(g_xa->CreateSourceVoice(&voice, &fmt))) {
        fprintf(stderr, "[SCENARIO] clip %08X: CreateSourceVoice failed\n", cue);
        return 1;
    }
    int volume = ma2_pc_ini_get_int("Audio", "Volume", 100);
    if (volume < 0) volume = 0; if (volume > 100) volume = 100;
    voice->SetVolume(g_editor ? 0.0f : (float)volume / 100.0f);
    XAUDIO2_BUFFER buffer{};
    buffer.AudioBytes = bytes; buffer.pAudioData = pcm; buffer.Flags = XAUDIO2_END_OF_STREAM;
    if (FAILED(voice->SubmitSourceBuffer(&buffer)) || FAILED(voice->Start(0))) {
        voice->DestroyVoice();
        return 1;
    }
    g_playing.push_back({voice, cue});
    fprintf(stderr, "[SCENARIO] clip %08X playing: %u Hz, %u ch, %u bytes, volume %d\n",
            cue, (unsigned)fmt.nSamplesPerSec, (unsigned)fmt.nChannels, bytes, volume);
    return 1;
}

// While the Scenario Editor opened from Custom Scenarios is on screen, the game makes no sound: its own output ramps to 0
// (apu_core.c) and the clips above play at volume 0. Up to 1.2.7 this was a mute in Windows' volume mixer. Windows keeps that
// one for the next start, so a crash or a shutdown in the editor left the game silent for good (report S7FBMW).
extern "C" void mcpx_apu_set_editor(int on_screen);
extern "C" void ma2_scn_audio_mute_process(int mute)
{
    mcpx_apu_set_editor(mute);
    std::lock_guard<std::mutex> guard(g_lock);
    g_editor = mute != 0;
    int volume = ma2_pc_ini_get_int("Audio", "Volume", 100);
    if (volume < 0) volume = 0; if (volume > 100) volume = 100;
    for (auto &p : g_playing) p.voice->SetVolume(g_editor ? 0.0f : (float)volume / 100.0f);
    fprintf(stderr, "[SCENARIO] editor: game sound %s\n", mute ? "off" : "on");
}

// Takes such a leftover mute away, on every output (the mute went to the one in use at that moment). main.c calls it once.
#include <mmdeviceapi.h>
#include <audiopolicy.h>
static int unmute_outputs()
{
    IMMDeviceEnumerator *en = nullptr; IMMDeviceCollection *all = nullptr;
    UINT n = 0; int freed = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en)) &&
        SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all))) all->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        IMMDevice *dev = nullptr; IAudioSessionManager *mgr = nullptr; ISimpleAudioVolume *v = nullptr;
        BOOL muted = FALSE;
        if (SUCCEEDED(all->Item(i, &dev)) &&
            SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, (void **)&mgr)) &&
            SUCCEEDED(mgr->GetSimpleAudioVolume(nullptr, FALSE, &v)) && SUCCEEDED(v->GetMute(&muted))) {
            if (muted && SUCCEEDED(v->SetMute(FALSE, nullptr))) freed++;
        }
        if (v) v->Release();
        if (mgr) mgr->Release();
        if (dev) dev->Release();
    }
    if (all) all->Release();
    if (en) en->Release();
    return freed;
}
static DWORD WINAPI unmute_thread(LPVOID)
{
    int freed = 0;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) { freed = unmute_outputs(); CoUninitialize(); }
    if (freed) fprintf(stderr, "[AUDIO] the game was muted in Windows' volume mixer, left behind by the Scenario Editor: muted no more (%d output(s))\n", freed);
    return 0;
}
extern "C" void ma2_scn_audio_unmute(void)
{
    HANDLE t = CreateThread(nullptr, 0, unmute_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
