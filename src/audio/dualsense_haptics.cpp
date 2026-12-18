#include "dualsense_haptics.h"
#include "dualsense_haptics_dsp.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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

constexpr uint32_t kRingFrames = 16384; // ~341 ms at 48 kHz, power of 2
constexpr uint32_t kRingMask = kRingFrames - 1;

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
#endif

} // namespace

struct DualSenseHaptics::Impl {
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> enabled{true};
    std::atomic<int> gain_db{8};
    std::atomic<float> master_scale{1.0f};
    std::atomic<bool> playing{false};

    // Lock-free SPSC stereo int16 ring buffer
    std::array<int16_t, kRingFrames * 2> ring{};
    std::atomic<uint32_t> write_pos{0};
    std::atomic<uint32_t> read_pos{0};
    std::atomic<uint32_t> src_rate{48000};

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
        std::vector<float> tmp_quad;

        while (!stop_requested.load(std::memory_order_acquire)) {
            if (!enumerator || !enabled.load(std::memory_order_relaxed)) {
                playing.store(false, std::memory_order_relaxed);
                // Drain stale ring samples while disabled
                read_pos.store(write_pos.load(std::memory_order_acquire), std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            uint32_t dev_rate = 48000;
            IMMDevice* dev = find_dualsense_4ch_endpoint(enumerator, dev_rate);
            if (!dev) {
                playing.store(false, std::memory_order_relaxed);
                read_pos.store(write_pos.load(std::memory_order_acquire), std::memory_order_release);
                for (int w = 0; w < 20 && !stop_requested.load(std::memory_order_acquire); ++w) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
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
                                  << mix_fmt->nSamplesPerSec << " Hz, speaker silent, gain=+"
                                  << gain_db.load(std::memory_order_relaxed) << " dB).\n" << std::flush;
                    }
                }
            }

            if (ok) {
                // Flush ring buffer before starting playback
                read_pos.store(write_pos.load(std::memory_order_acquire), std::memory_order_release);
                tmp_stereo.resize(buf_frames * 2);
                tmp_quad.resize(buf_frames * 4);

                while (!stop_requested.load(std::memory_order_acquire) &&
                       enabled.load(std::memory_order_relaxed)) {
                    UINT32 padding = 0;
                    if (FAILED(client->GetCurrentPadding(&padding))) break;
                    const UINT32 avail = (buf_frames > padding) ? (buf_frames - padding) : 0;
                    if (avail == 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        continue;
                    }

                    BYTE* dst = nullptr;
                    if (FAILED(render->GetBuffer(avail, &dst)) || !dst) break;

                    const uint32_t wp = write_pos.load(std::memory_order_acquire);
                    uint32_t rp = read_pos.load(std::memory_order_relaxed);
                    const uint32_t queued = wp - rp;

                    // Keep latency low: if ring has > 40ms queued, skip ahead
                    if (queued > buf_frames * 2) {
                        rp = wp - buf_frames;
                    }

                    const uint32_t take = std::min<uint32_t>(avail, wp - rp);
                    for (uint32_t i = 0; i < take; ++i) {
                        const uint32_t idx = (rp + i) & kRingMask;
                        tmp_stereo[i * 2 + 0] = ring[idx * 2 + 0];
                        tmp_stereo[i * 2 + 1] = ring[idx * 2 + 1];
                    }
                    if (take < avail) {
                        std::memset(&tmp_stereo[take * 2], 0, (avail - take) * 2 * sizeof(int16_t));
                    }
                    read_pos.store(rp + take, std::memory_order_release);

                    const float scale = master_scale.load(std::memory_order_relaxed);
                    if (scale <= 0.001f) {
                        std::memset(dst, 0, avail * 4 * sizeof(float));
                    } else {
                        dsp.process_stereo_s16_to_4ch_f32(
                            tmp_stereo.data(),
                            reinterpret_cast<float*>(dst),
                            avail,
                            gain_db.load(std::memory_order_relaxed),
                            scale);
                    }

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

void DualSenseHaptics::set_gain_db(int gain_db) {
    m_impl->gain_db.store(std::clamp(gain_db, 0, 14), std::memory_order_relaxed);
}

void DualSenseHaptics::set_master_scale(float scale) {
    m_impl->master_scale.store(std::clamp(scale, 0.0f, 2.0f), std::memory_order_relaxed);
}

bool DualSenseHaptics::is_playing() const {
    return m_impl->playing.load(std::memory_order_relaxed);
}

void DualSenseHaptics::push_stereo_s16(const int16_t* interleaved_lr, size_t frame_count, uint32_t sample_rate) {
    if (!interleaved_lr || frame_count == 0) return;
    if (!m_impl->playing.load(std::memory_order_relaxed)) return;
    m_impl->src_rate.store(sample_rate, std::memory_order_relaxed);

    uint32_t wp = m_impl->write_pos.load(std::memory_order_relaxed);
    const size_t n = std::min<size_t>(frame_count, kRingFrames / 2);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t idx = (wp + static_cast<uint32_t>(i)) & kRingMask;
        m_impl->ring[idx * 2 + 0] = interleaved_lr[i * 2 + 0];
        m_impl->ring[idx * 2 + 1] = interleaved_lr[i * 2 + 1];
    }
    m_impl->write_pos.store(wp + static_cast<uint32_t>(n), std::memory_order_release);
}

} // namespace lcs::audio
