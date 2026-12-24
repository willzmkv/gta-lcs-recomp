#include "dualsense_haptics.h"
#include "dualsense_haptics_dsp.h"
#include "dualsense_bluetooth.h"
#include "stereo_ring.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if defined(LCS_HAS_SDL3)
#include <SDL3/SDL.h>
#include "input/gamepad.h"
#endif

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#endif

namespace lcs::audio {

namespace {

#if defined(LCS_PLATFORM_WINDOWS)
bool is_dualsense_endpoint_name(const std::wstring& name) {
    std::wstring low = name;
    for (wchar_t& c : low) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return low.find(L"dualsense") != std::wstring::npos ||
           low.find(L"wireless controller") != std::wstring::npos;
}

IMMDevice* find_dualsense_4ch_endpoint(IMMDeviceEnumerator* enumerator, uint32_t& out_rate) {
    IMMDeviceCollection* col = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)) || !col) {
        return nullptr;
    }
    UINT count = 0;
    col->GetCount(&count);
    IMMDevice* found = nullptr;

    for (UINT i = 0; i < count && !found; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev)) || !dev) continue;

        IPropertyStore* props = nullptr;
        std::wstring friendly;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                friendly = pv.pwszVal;
            }
            PropVariantClear(&pv);
            props->Release();
        }

        if (!is_dualsense_endpoint_name(friendly)) {
            dev->Release();
            continue;
        }

        IAudioClient* ac = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac))) && ac) {
            WAVEFORMATEX* wf = nullptr;
            if (SUCCEEDED(ac->GetMixFormat(&wf)) && wf) {
                if (wf->nChannels == 4) {
                    out_rate = wf->nSamplesPerSec;
                    found = dev;
                    dev->AddRef();
                } else {
                    static bool s_logged_skip = false;
                    if (!s_logged_skip) {
                        s_logged_skip = true;
                        std::cout << "[DualSenseHaptics] Skipping non-4-channel controller endpoint (ch="
                                  << wf->nChannels << ").\n";
                    }
                }
                CoTaskMemFree(wf);
            }
            ac->Release();
        }
        dev->Release();
    }
    col->Release();
    return found;
}
#elif defined(LCS_HAS_SDL3)
// The controller's own sound card, when it shows its four channels; 0 when it is not there.
SDL_AudioDeviceID find_dualsense_4ch_device() {
    int count = 0;
    SDL_AudioDeviceID found = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    for (int i = 0; ids && i < count && !found; ++i) {
        const char* raw = SDL_GetAudioDeviceName(ids[i]);
        std::string name = raw ? raw : "";
        for (char& c : name) c = static_cast<char>(SDL_tolower(static_cast<unsigned char>(c)));
        if (name.find("dualsense") == std::string::npos && name.find("wireless controller") == std::string::npos) continue;
        SDL_AudioSpec spec{};
        if (SDL_GetAudioDeviceFormat(ids[i], &spec, nullptr) && spec.channels == 4) found = ids[i];
    }
    SDL_free(ids);
    return found;
}
#endif

} // namespace

struct DualSenseHaptics::Impl {
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> enabled{true};
    std::atomic<int> strength{50};
    std::atomic<float> master_scale{1.0f};
    std::atomic<bool> playing{false};

    StereoRing haptics;
    StereoRing speaker;
    std::atomic<int> speaker_mode{0};

    bool wanted() const {
        return enabled.load(std::memory_order_relaxed) || speaker_mode.load(std::memory_order_relaxed) != 0;
    }
    void drop_waiting() {
        haptics.clear();
        speaker.clear();
    }

    // No sound card of a controller: for the next two seconds, looks for one connected by Bluetooth and plays on it.
    void wait_or_play_bluetooth() {
#if defined(LCS_HAS_SDL3)
        for (int w = 0; w < 20 && wanted() && !stop_requested.load(std::memory_order_acquire); ++w) {
            if (SDL_hid_device* dev = lcs::input::GamepadDriver::instance().take_bluetooth_dualsense()) {
                play_bluetooth(dev);
                return;
            }
            drop_waiting();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
#endif
    }

#if defined(LCS_HAS_SDL3)
    void play_bluetooth(SDL_hid_device* dev) {
        BluetoothSound out(dev);
        if (!out.ok()) return;
        const int cables = lcs::input::GamepadDriver::instance().wired_dualsenses();
        DualSenseHapticsDsp dsp;
        dsp.reset(ds_bt::kRate, 180.0f);
        std::vector<int16_t> tmp_stereo(ds_bt::kFrame * 2), tmp_speaker(ds_bt::kFrame * 2);
        std::vector<float> quad(ds_bt::kFrame * 4);
        SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
        drop_waiting();
        playing.store(true, std::memory_order_relaxed);
        std::cout << "[DualSenseHaptics] Bluetooth sound active.\n" << std::flush;
        while (!stop_requested.load(std::memory_order_acquire) && wanted() &&
               lcs::input::GamepadDriver::instance().wired_dualsenses() <= cables) {
            haptics.pop(tmp_stereo.data(), ds_bt::kFrame, ds_bt::kRate);
            speaker.pop(tmp_speaker.data(), ds_bt::kFrame, ds_bt::kRate);
            dsp.process_stereo_s16_to_4ch_f32(
                tmp_stereo.data(), quad.data(), ds_bt::kFrame, strength.load(std::memory_order_relaxed),
                enabled.load(std::memory_order_relaxed) ? master_scale.load(std::memory_order_relaxed) : 0.0f,
                speaker_mode.load(std::memory_order_relaxed) ? tmp_speaker.data() : nullptr);
            if (!out.play(quad.data())) break;
        }
        playing.store(false, std::memory_order_relaxed);
        out.finish();
        std::cout << "[DualSenseHaptics] Bluetooth sound stopped (" << out.summary() << ").\n" << std::flush;
    }
#endif

    std::thread worker;
    bool started = false;

    void worker_loop() {
#if defined(LCS_PLATFORM_WINDOWS)
        const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool com_init = SUCCEEDED(com_hr);

        IMMDeviceEnumerator* enumerator = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator)))) {
            enumerator = nullptr;
        }

        DualSenseHapticsDsp dsp;
        std::vector<int16_t> tmp_stereo;
        std::vector<int16_t> tmp_speaker;

        while (!stop_requested.load(std::memory_order_acquire)) {
            if (!enumerator || !wanted()) {
                playing.store(false, std::memory_order_relaxed);
                drop_waiting();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            uint32_t dev_rate = 48000;
            IMMDevice* dev = find_dualsense_4ch_endpoint(enumerator, dev_rate);
            if (!dev) {
                playing.store(false, std::memory_order_relaxed);
                drop_waiting();
                wait_or_play_bluetooth();
                continue;
            }

            IAudioClient* client = nullptr;
            IAudioRenderClient* render = nullptr;
            WAVEFORMATEX* mix_fmt = nullptr;
            UINT32 buf_frames = 0;
            bool ok = false;

            if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client))) && client) {
                if (SUCCEEDED(client->GetMixFormat(&mix_fmt)) && mix_fmt && mix_fmt->nChannels == 4) {
                    // Request 20 ms shared-mode buffer
                    constexpr REFERENCE_TIME kBufDur = 200000; // 20 ms in 100ns units
                    if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kBufDur, 0, mix_fmt, nullptr)) &&
                        SUCCEEDED(client->GetBufferSize(&buf_frames)) &&
                        SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render))) &&
                        SUCCEEDED(client->Start())) {
                        ok = true;
                        dsp.reset(mix_fmt->nSamplesPerSec, 180.0f);
                        playing.store(true, std::memory_order_relaxed);
                        std::cout << "[DualSenseHaptics] USB PadHaptics active (4-ch @ "
                                  << mix_fmt->nSamplesPerSec << " Hz, strength "
                                  << strength.load(std::memory_order_relaxed) << "%).\n" << std::flush;
                    }
                }
            }

            if (ok) {
                drop_waiting();
                tmp_stereo.resize(buf_frames * 2);
                tmp_speaker.resize(buf_frames * 2);
                const uint32_t rate = mix_fmt->nSamplesPerSec;

                while (!stop_requested.load(std::memory_order_acquire) && wanted()) {
                    UINT32 padding = 0;
                    if (FAILED(client->GetCurrentPadding(&padding))) break;
                    const UINT32 avail = (buf_frames > padding) ? (buf_frames - padding) : 0;
                    if (avail == 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        continue;
                    }

                    BYTE* dst = nullptr;
                    if (FAILED(render->GetBuffer(avail, &dst)) || !dst) break;

                    haptics.pop(tmp_stereo.data(), avail, rate);
                    speaker.pop(tmp_speaker.data(), avail, rate);
                    const bool haptics_on = enabled.load(std::memory_order_relaxed);
                    dsp.process_stereo_s16_to_4ch_f32(
                        tmp_stereo.data(), reinterpret_cast<float*>(dst), avail, strength.load(std::memory_order_relaxed),
                        haptics_on ? master_scale.load(std::memory_order_relaxed) : 0.0f,
                        speaker_mode.load(std::memory_order_relaxed) ? tmp_speaker.data() : nullptr);

                    if (FAILED(render->ReleaseBuffer(avail, 0))) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }

                client->Stop();
                playing.store(false, std::memory_order_relaxed);
                std::cout << "[DualSenseHaptics] USB PadHaptics stopped.\n" << std::flush;
            }

            if (mix_fmt) CoTaskMemFree(mix_fmt);
            if (render) render->Release();
            if (client) client->Release();
            dev->Release();
        }

        if (enumerator) enumerator->Release();
        if (com_init) CoUninitialize();
#elif defined(LCS_HAS_SDL3)
        constexpr int kRate = 48000;
        constexpr int kBlock = 240;  // 5 ms
        DualSenseHapticsDsp dsp;
        std::vector<int16_t> tmp_stereo(kBlock * 2), tmp_speaker(kBlock * 2);
        std::vector<float> quad(kBlock * 4);
        const int block_bytes = static_cast<int>(quad.size() * sizeof(float));

        while (!stop_requested.load(std::memory_order_acquire)) {
            const SDL_AudioDeviceID dev = wanted() ? find_dualsense_4ch_device() : 0;
            const SDL_AudioSpec spec{SDL_AUDIO_F32, 4, kRate};
            SDL_AudioStream* stream = dev ? SDL_OpenAudioDeviceStream(dev, &spec, nullptr, nullptr) : nullptr;
            if (!stream) {
                drop_waiting();
                if (wanted()) wait_or_play_bluetooth();
                else std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            SDL_ResumeAudioStreamDevice(stream);
            dsp.reset(kRate, 180.0f);
            drop_waiting();
            playing.store(true, std::memory_order_relaxed);
            std::cout << "[DualSenseHaptics] USB PadHaptics active (4-ch, SDL).\n" << std::flush;
            auto last_look = std::chrono::steady_clock::now();
            while (!stop_requested.load(std::memory_order_acquire) && wanted()) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_look > std::chrono::seconds(2)) {  // unplugged: SDL would move the stream to another card
                    last_look = now;
                    if (find_dualsense_4ch_device() != dev) break;
                }
                if (SDL_GetAudioStreamQueued(stream) >= block_bytes * 4) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    continue;
                }
                haptics.pop(tmp_stereo.data(), kBlock, kRate);
                speaker.pop(tmp_speaker.data(), kBlock, kRate);
                dsp.process_stereo_s16_to_4ch_f32(
                    tmp_stereo.data(), quad.data(), kBlock, strength.load(std::memory_order_relaxed),
                    enabled.load(std::memory_order_relaxed) ? master_scale.load(std::memory_order_relaxed) : 0.0f,
                    speaker_mode.load(std::memory_order_relaxed) ? tmp_speaker.data() : nullptr);
                if (!SDL_PutAudioStreamData(stream, quad.data(), block_bytes)) break;
            }
            playing.store(false, std::memory_order_relaxed);
            SDL_DestroyAudioStream(stream);
        }
#endif
    }
};

DualSenseHaptics& DualSenseHaptics::instance() {
    static DualSenseHaptics s_inst;
    return s_inst;
}

DualSenseHaptics::DualSenseHaptics() : m_impl(new Impl()) {}

DualSenseHaptics::~DualSenseHaptics() {
    stop();
    delete m_impl;
}

void DualSenseHaptics::start() {
    if (m_impl->started) return;
    m_impl->stop_requested.store(false, std::memory_order_release);
    m_impl->worker = std::thread([this]() { m_impl->worker_loop(); });
    m_impl->started = true;
}

void DualSenseHaptics::stop() {
    if (!m_impl->started) return;
    m_impl->stop_requested.store(true, std::memory_order_release);
    if (m_impl->worker.joinable()) {
        m_impl->worker.join();
    }
    m_impl->started = false;
}

void DualSenseHaptics::set_enabled(bool enabled) {
    m_impl->enabled.store(enabled, std::memory_order_relaxed);
}

void DualSenseHaptics::set_strength(int percent) {
    m_impl->strength.store(std::clamp(percent, 0, 100), std::memory_order_relaxed);
}

void DualSenseHaptics::set_master_scale(float scale) {
    m_impl->master_scale.store(std::clamp(scale, 0.0f, 2.0f), std::memory_order_relaxed);
}

bool DualSenseHaptics::is_playing() const {
    return m_impl->playing.load(std::memory_order_relaxed);
}

void DualSenseHaptics::push_stereo_s16(const int16_t* interleaved_lr, size_t frame_count, uint32_t sample_rate) {
    if (m_impl->playing.load(std::memory_order_relaxed)) m_impl->haptics.push(interleaved_lr, frame_count, sample_rate);
}

void DualSenseHaptics::set_speaker_mode(int mode) {
    m_impl->speaker_mode.store(std::clamp(mode, 0, 2), std::memory_order_relaxed);
}

int DualSenseHaptics::speaker_mode() const {
    // LCS_DIAG_SPEAKER=1: as if a controller were playing, to measure what its speaker would get.
    static const bool s_pretend = std::getenv("LCS_DIAG_SPEAKER") != nullptr;
    return is_playing() || s_pretend ? m_impl->speaker_mode.load(std::memory_order_relaxed) : 0;
}

void DualSenseHaptics::push_speaker_s16(const int16_t* interleaved_lr, size_t frame_count, uint32_t sample_rate) {
    if (m_impl->playing.load(std::memory_order_relaxed)) m_impl->speaker.push(interleaved_lr, frame_count, sample_rate);
    static const bool s_log = std::getenv("LCS_DIAG_SPEAKER") != nullptr;
    if (!s_log || !interleaved_lr) return;
    static int s_peak = 0;
    static size_t s_frames = 0;
    for (size_t i = 0; i < frame_count * 2; ++i) s_peak = std::max(s_peak, std::abs(static_cast<int>(interleaved_lr[i])));
    if ((s_frames += frame_count) >= sample_rate) {
        std::cout << "[DualSenseSpeaker] peak=" << s_peak << "\n" << std::flush;
        s_peak = 0;
        s_frames = 0;
    }
}

} // namespace lcs::audio
