#include "sound.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

#ifdef _WIN32 // (waveOut; elsewhere the launcher is silent for now - see the end)
namespace sound
{
    namespace
    {
        constexpr int kSampleRate = 44100;
        constexpr int kChannels = 2;
        constexpr int kBufferSize = 2048; // ~46.4ms buffer
        constexpr int kMaxVoices = 8;

        struct PcmClip
        {
            std::vector<float> samples; // Interleaved stereo L, R float [-1.0f, +1.0f]
        };

        PcmClip g_clips[3]; // Nav = 0, Back = 1, Play = 2

        struct Voice
        {
            Sfx sfx = Sfx::Nav;
            size_t cursor = 0;
            float volume = 1.0f;
            float attackGain = 0.0f;    // ramps 0.0 -> 1.0 over ~2ms to eliminate DC click
            float attackStep = 0.0f;
            float fadeOutSpeed = 0.0f;  // > 0 means fading out over ~30ms
            bool active = false;
        };

        Voice g_voices[kMaxVoices];
        std::mutex g_audioMutex;
        std::atomic<bool> g_running{false};
        std::thread g_audioThread;
        HWAVEOUT g_hWaveOut = NULL;

        // Debounce / rate limiter to prevent crackling if triggered in the same millisecond
        std::chrono::steady_clock::time_point g_lastPlayTime[3]{};

        // the Kaiser window's I0 (the zeroth modified Bessel function), by its series
        double besselI0(double x)
        {
            double sum = 1.0, term = 1.0;
            for (int k = 1; k < 30; ++k)
            {
                term *= (x / (2.0 * k)) * (x / (2.0 * k));
                sum += term;
            }
            return sum;
        }

        // 16-bit PCM (1 or 2 channels) at any rate into the mixer's 44100 Hz stereo, softened: the game's bank is 25 kHz,
        // and a straight line between its samples leaves mirror images of everything above 12.5 kHz - the hiss that made
        // the clicks sound crisp. A windowed sinc (Kaiser, 32 taps) keeps only what the recording holds, a gentle low
        // pass (8 kHz) rounds off the top, and the clip starts and ends on silence.
        void resampleInto(const int16_t *srcSamples, size_t totalSrcFrames, int channels, int srcRate, PcmClip &outClip)
        {
            outClip.samples.clear();
            if (!srcSamples || totalSrcFrames == 0 || channels < 1 || srcRate <= 0)
                return;
            const double ratio = static_cast<double>(srcRate) / static_cast<double>(kSampleRate);
            const size_t totalDstFrames = static_cast<size_t>(std::ceil(totalSrcFrames / ratio));
            outClip.samples.resize(totalDstFrames * kChannels);

            constexpr int kHalf = 16;          // taps each side
            constexpr double kBeta = 8.0;      // the window's shape: ~-80 dB stop band
            // the cut, as a fraction of the source's Nyquist: 90 % of the lower of the two rates' halves
            const double cut = 0.90 * std::min(1.0, 1.0 / ratio);
            const double i0Beta = besselI0(kBeta);
            constexpr double kPi = 3.14159265358979323846;
            auto sampleAt = [&](long idx, int ch) -> double {
                if (idx < 0 || idx >= long(totalSrcFrames))
                    return 0.0;
                return srcSamples[size_t(idx) * channels + (channels == 1 ? 0 : ch)] / 32768.0;
            };
            for (size_t df = 0; df < totalDstFrames; ++df)
            {
                const double pos = double(df) * ratio;
                const long base = long(std::floor(pos));
                double acc[2] = {0, 0}, wsum = 0;
                for (long k = -kHalf + 1; k <= kHalf; ++k)
                {
                    const long idx = base + k;
                    const double t = double(idx) - pos;             // in source samples
                    const double x = t / double(kHalf);             // -1..1 across the window
                    if (x <= -1.0 || x >= 1.0)
                        continue;
                    const double arg = kPi * cut * t;
                    const double sinc = std::abs(arg) < 1e-9 ? 1.0 : std::sin(arg) / arg;
                    const double w = cut * sinc * besselI0(kBeta * std::sqrt(1.0 - x * x)) / i0Beta;
                    wsum += w;
                    acc[0] += sampleAt(idx, 0) * w;
                    acc[1] += sampleAt(idx, 1) * w;
                }
                const double norm = wsum > 1e-6 ? cut / wsum : 1.0; // unity gain at DC near the clip's ends too
                outClip.samples[df * 2 + 0] = float(acc[0] * norm / cut);
                outClip.samples[df * 2 + 1] = float(acc[1] * norm / cut);
            }

            // a gentle low pass (RBJ biquad, 8 kHz, Q 0.6) and a little headroom
            {
                constexpr double kFc = 8000.0, kQ = 0.6, kGain = 0.85;
                const double w0 = 2.0 * kPi * kFc / kSampleRate, cw = std::cos(w0), alpha = std::sin(w0) / (2.0 * kQ);
                const double a0 = 1.0 + alpha;
                const double b0 = (1.0 - cw) / 2.0 / a0, b1 = (1.0 - cw) / a0, b2 = b0;
                const double a1 = -2.0 * cw / a0, a2 = (1.0 - alpha) / a0;
                for (int ch = 0; ch < 2; ++ch)
                {
                    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
                    for (size_t f = 0; f < totalDstFrames; ++f)
                    {
                        float &v = outClip.samples[f * 2 + size_t(ch)];
                        const double x0 = v;
                        const double y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
                        x2 = x1, x1 = x0, y2 = y1, y1 = y0;
                        v = float(y0 * kGain);
                    }
                }
            }

            // the first 1.5 ms fade in and the last 4 ms fade out: no click at either end
            const size_t head = std::min<size_t>(totalDstFrames, kSampleRate * 3 / 2000);
            for (size_t k = 0; k < head; ++k)
            {
                const float g = float(k) / float(head);
                outClip.samples[k * 2] *= g;
                outClip.samples[k * 2 + 1] *= g;
            }
            const size_t tail = std::min<size_t>(totalDstFrames, kSampleRate * 4 / 1000);
            for (size_t k = 0; k < tail; ++k)
            {
                const float g = float(k) / float(tail);
                const size_t f = totalDstFrames - 1 - k;
                outClip.samples[f * 2] *= g;
                outClip.samples[f * 2 + 1] *= g;
            }
        }

        // Liberty City Stories' own menu sounds, from the player's iPad copy (never shipped): the SFX bank
        // assets/ipad/AUDIO/NonPedBank.RAW, 16-bit mono PCM, and NonPedBankLUT.dat, 16-byte entries {offset, size,
        // sample rate, loop start}. cAudioManager::ProcessFrontEnd plays these for the game's menus: 0xC3 moving
        // (sample 5522), 0xC4 confirming (5518), 0xC5 going back (5515).
        constexpr uint32_t kBankSample[3] = {5522, 5515, 5518}; // Nav, Back, Play
        std::vector<fs::path> g_bankDirs;                     // where the bank may be (set by init)
        std::chrono::steady_clock::time_point g_lastBankTry{}; // a missing bank is looked for again now and then
        bool g_fromBank = false;                               // the clips are the game's (not the stand-ins)

        bool loadFromBank(const fs::path &dir, uint32_t index, PcmClip &out)
        {
            std::ifstream lut(dir / "NonPedBankLUT.dat", std::ios::binary);
            if (!lut)
                return false;
            uint32_t entry[4] = {};
            lut.seekg(std::streamoff(index) * 16);
            if (!lut.read(reinterpret_cast<char *>(entry), sizeof(entry)))
                return false;
            const uint32_t offset = entry[0], size = entry[1], rate = entry[2];
            if (size < 64 || size > (1u << 22) || rate < 4000 || rate > 96000)
                return false;
            std::ifstream raw(dir / "NonPedBank.RAW", std::ios::binary);
            if (!raw)
                return false;
            std::vector<int16_t> pcm(size / 2);
            raw.seekg(std::streamoff(offset));
            if (!raw.read(reinterpret_cast<char *>(pcm.data()), std::streamsize(pcm.size() * 2)))
                return false;
            resampleInto(pcm.data(), pcm.size(), 1, int(rate), out);
            return !out.samples.empty();
        }

        // Stand-ins until the player's copy is set up: short soft blips made here (not anyone's recording) - a tick
        // for moving, a lower falling one for going back, a brighter rising one for playing
        void synthesize(int which, PcmClip &out)
        {
            constexpr int kRate = 44100;
            const float dur = which == 2 ? 0.11f : 0.05f;
            const float f0 = which == 0 ? 1650.0f : which == 1 ? 1180.0f : 880.0f;
            const float f1 = which == 0 ? 1650.0f : which == 1 ? 760.0f : 1480.0f;
            const int n = int(dur * kRate);
            std::vector<int16_t> pcm(size_t(n), 0);
            float phase = 0.0f;
            for (int i = 0; i < n; ++i)
            {
                const float t = float(i) / float(n);
                const float f = f0 + (f1 - f0) * t;
                phase += 6.2831853f * f / kRate;
                const float env = std::min(1.0f, float(i) / (kRate * 0.002f)) * std::exp(-t * (which == 2 ? 3.5f : 6.0f));
                pcm[size_t(i)] = int16_t(std::sin(phase) * env * 0.32f * 32767.0f);
            }
            resampleInto(pcm.data(), pcm.size(), 1, kRate, out);
        }

        // the game's sounds when the bank is there; else the stand-ins (and the bank looked for again later)
        void loadClips()
        {
            for (const fs::path &dir : g_bankDirs)
            {
                PcmClip clips[3];
                bool all = true;
                for (int i = 0; i < 3 && all; ++i)
                    all = loadFromBank(dir, kBankSample[i], clips[i]);
                if (all)
                {
                    for (int i = 0; i < 3; ++i)
                        g_clips[i] = std::move(clips[i]);
                    g_fromBank = true;
                    return;
                }
            }
            for (int i = 0; i < 3; ++i)
                if (g_clips[i].samples.empty())
                    synthesize(i, g_clips[i]);
        }

#ifdef _WIN32
        void audioWorker()
        {
            WAVEHDR headers[2]{};
            std::vector<int16_t> buffers[2];
            buffers[0].resize(kBufferSize * kChannels);
            buffers[1].resize(kBufferSize * kChannels);

            HANDLE hBufferEvent = CreateEvent(NULL, FALSE, FALSE, NULL);

            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_PCM;
            wfx.nChannels = kChannels;
            wfx.nSamplesPerSec = kSampleRate;
            wfx.nAvgBytesPerSec = kSampleRate * kChannels * sizeof(int16_t);
            wfx.nBlockAlign = kChannels * sizeof(int16_t);
            wfx.wBitsPerSample = 16;

            if (waveOutOpen(&g_hWaveOut, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(hBufferEvent), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
            {
                CloseHandle(hBufferEvent);
                return;
            }

            for (int i = 0; i < 2; ++i)
            {
                std::memset(&headers[i], 0, sizeof(WAVEHDR));
                headers[i].lpData = reinterpret_cast<LPSTR>(buffers[i].data());
                headers[i].dwBufferLength = static_cast<DWORD>(buffers[i].size() * sizeof(int16_t));
                waveOutPrepareHeader(g_hWaveOut, &headers[i], sizeof(WAVEHDR));
                headers[i].dwFlags |= WHDR_DONE;
            }

            int bufIdx = 0;
            while (g_running.load(std::memory_order_relaxed))
            {
                WAVEHDR &hdr = headers[bufIdx];
                if (!(hdr.dwFlags & WHDR_DONE))
                {
                    WaitForSingleObject(hBufferEvent, 20);
                    continue;
                }

                std::vector<int16_t> &buf = buffers[bufIdx];

                {
                    std::lock_guard<std::mutex> lock(g_audioMutex);
                    for (int f = 0; f < kBufferSize; ++f)
                    {
                        float sumL = 0.0f, sumR = 0.0f;
                        for (auto &v : g_voices)
                        {
                            if (!v.active)
                                continue;

                            const auto &clip = g_clips[static_cast<int>(v.sfx)];
                            if (v.cursor + 1 >= clip.samples.size())
                            {
                                v.active = false;
                                continue;
                            }

                            // Anti-click attack envelope
                            if (v.attackGain < 1.0f)
                            {
                                v.attackGain = std::min(1.0f, v.attackGain + v.attackStep);
                            }

                            // Effective sample gain
                            const float gain = v.volume * v.attackGain;
                            sumL += clip.samples[v.cursor] * gain;
                            sumR += clip.samples[v.cursor + 1] * gain;
                            v.cursor += 2;

                            // Smooth fade-out decrement
                            if (v.fadeOutSpeed > 0.0f)
                            {
                                v.volume -= v.fadeOutSpeed;
                                if (v.volume <= 0.0f)
                                {
                                    v.volume = 0.0f;
                                    v.active = false;
                                }
                            }
                        }

                        // Soft saturation limiter to prevent digital clipping
                        sumL = std::clamp(sumL, -0.98f, 0.98f);
                        sumR = std::clamp(sumR, -0.98f, 0.98f);
                        buf[f * 2 + 0] = static_cast<int16_t>(sumL * 32767.0f);
                        buf[f * 2 + 1] = static_cast<int16_t>(sumR * 32767.0f);
                    }
                }

                hdr.dwFlags &= ~WHDR_DONE;
                waveOutWrite(g_hWaveOut, &hdr, sizeof(WAVEHDR));
                bufIdx = 1 - bufIdx;
            }

            waveOutReset(g_hWaveOut);
            for (int i = 0; i < 2; ++i)
                waveOutUnprepareHeader(g_hWaveOut, &headers[i], sizeof(WAVEHDR));
            waveOutClose(g_hWaveOut);
            CloseHandle(hBufferEvent);
        }
#endif
    }

    void init(const fs::path &assetsDir)
    {
        // the bank where setup extracts the iPad copy: <root>/assets/ipad/AUDIO (assetsDir is <root>/launcher/assets)
        const fs::path root = assetsDir.parent_path().parent_path();
        g_bankDirs = {root / "assets" / "ipad" / "AUDIO", assetsDir.parent_path() / "assets" / "ipad" / "AUDIO"};
        g_lastBankTry = std::chrono::steady_clock::now();
        loadClips();

#ifdef _WIN32
        if (!g_running)
        {
            g_running = true;
            g_audioThread = std::thread(audioWorker);
        }
#endif
    }

    void play(Sfx sfx)
    {
#ifdef _WIN32
        const int sfxIdx = static_cast<int>(sfx);
        if (sfxIdx < 0 || sfxIdx >= 3)
            return;

        const auto now = std::chrono::steady_clock::now();
        // the player's copy set up since: its sounds replace the stand-ins (looked for at most every 3 s)
        if (!g_fromBank && now - g_lastBankTry > std::chrono::seconds(3))
        {
            g_lastBankTry = now;
            std::lock_guard<std::mutex> lock(g_audioMutex);
            loadClips();
        }
        if (g_clips[sfxIdx].samples.empty())
            return;

        // 1. Debounce check: If exact same SFX was played < 28ms ago, skip to prevent micro-stutter
        auto &lastTime = g_lastPlayTime[sfxIdx];
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTime).count();
        if (elapsedMs < 28)
            return;
        lastTime = now;

        std::lock_guard<std::mutex> lock(g_audioMutex);

        // 2. Smooth Crossfade / Fade-out on any active voice of the SAME SFX:
        // Instead of hard cutting or letting loud sounds stack additively, apply a fast 30ms smooth fade-out
        for (auto &v : g_voices)
        {
            if (v.active && v.sfx == sfx)
            {
                v.fadeOutSpeed = 1.0f / (kSampleRate * 0.030f); // 30ms smooth decay
            }
        }

        // 3. Allocate a free voice (or the oldest / quietest one)
        Voice *targetVoice = nullptr;
        float lowestVol = 999.0f;
        for (auto &v : g_voices)
        {
            if (!v.active)
            {
                targetVoice = &v;
                break;
            }
            if (v.fadeOutSpeed > 0.0f && v.volume < lowestVol)
            {
                lowestVol = v.volume;
                targetVoice = &v;
            }
        }

        if (!targetVoice)
            targetVoice = &g_voices[0];

        // 4. Initialize voice with 2ms anti-click attack and full volume
        targetVoice->active = true;
        targetVoice->sfx = sfx;
        targetVoice->cursor = 0;
        targetVoice->volume = 1.0f;
        targetVoice->attackGain = 0.0f;
        targetVoice->attackStep = 1.0f / (kSampleRate * 0.002f); // 2ms soft attack
        targetVoice->fadeOutSpeed = 0.0f;
#endif
    }

    void shutdown()
    {
#ifdef _WIN32
        if (g_running)
        {
            g_running = false;
            if (g_audioThread.joinable())
                g_audioThread.join();
        }
#endif
    }
}
#else
// Linux (and anything without waveOut): no sounds yet - the calls do nothing
namespace sound
{
    void init(const fs::path &) {}
    void play(Sfx) {}
    void shutdown() {}
}
#endif
