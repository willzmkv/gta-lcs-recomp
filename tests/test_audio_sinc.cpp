#include "test_harness.h"
#include "audio/polyphase_sinc.h"

#include <cmath>
#include <numbers>
#include <vector>

using lcs::audio::PolyphaseSincTable;

namespace {
constexpr double kPi = std::numbers::pi;

double dft_mag_db(const std::vector<float>& x, double freq_hz, double fs_hz) {
    double re = 0.0, im = 0.0;
    const size_t n = x.size();
    for (size_t i = 0; i < n; ++i) {
        // Hann window to avoid spectral leakage
        const double w = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n - 1)));
        const double ang = 2.0 * kPi * freq_hz * static_cast<double>(i) / fs_hz;
        re += static_cast<double>(x[i]) * w * std::cos(ang);
        im -= static_cast<double>(x[i]) * w * std::sin(ang);
    }
    const double mag = std::sqrt(re * re + im * im) / static_cast<double>(n);
    return 20.0 * std::log10(std::max(mag, 1e-12));
}
} // namespace

LCS_TEST(dc_unity_gain_across_all_phases) {
    const auto& tbl = lcs::audio::default_polyphase_sinc();
    std::vector<int16_t> dc(128, 12345);
    for (int p = 0; p <= 64; ++p) {
        const float frac = static_cast<float>(p) / 64.0f;
        const float out = tbl.sample_mono(dc, 64, frac);
        EXPECT_TRUE(std::fabs(out - 12345.0f) < 0.05f);
    }
}

LCS_TEST(imaging_rejection_25khz_to_44100hz_exceeds_55db) {
    // 25 kHz SFX upsampled to 44.1 kHz (matching LCS NonPedBank -> SDL output).
    // A 4 kHz sine at 25 kHz produces a strong spectral image at 25 - 4 = 21 kHz
    // under linear interpolation (~-26 dB); a 32-tap Kaiser sinc must suppress it > 55 dB.
    const auto& tbl = lcs::audio::default_polyphase_sinc();
    constexpr double kInFs = 25000.0;
    constexpr double kOutFs = 44100.0;
    constexpr double kToneHz = 4000.0;

    std::vector<int16_t> in(2048);
    for (size_t i = 0; i < in.size(); ++i) {
        in[i] = static_cast<int16_t>(std::lround(20000.0 * std::sin(2.0 * kPi * kToneHz * static_cast<double>(i) / kInFs)));
    }

    std::vector<float> out;
    out.reserve(2048);
    const double step = kInFs / kOutFs;
    for (size_t i = 0; i < 2048; ++i) {
        const double pos = 64.0 + static_cast<double>(i) * step;
        const size_t idx0 = static_cast<size_t>(pos);
        const float frac = static_cast<float>(pos - static_cast<double>(idx0));
        out.push_back(tbl.sample_mono(in, idx0, frac));
    }

    const double fund_db = dft_mag_db(out, kToneHz, kOutFs);
    const double img_db = dft_mag_db(out, kInFs - kToneHz, kOutFs); // 21 kHz image
    const double rejection_db = fund_db - img_db;
    EXPECT_TRUE(rejection_db > 55.0);
}

LCS_TEST(boundary_and_next_buffer_continuity) {
    const auto& tbl = lcs::audio::default_polyphase_sinc();
    // Non-constant sine split across two buffers must match the contiguous buffer bit-for-bit.
    std::vector<int16_t> full(128);
    for (size_t i = 0; i < full.size(); ++i) {
        full[i] = static_cast<int16_t>(std::lround(16000.0 * std::sin(2.0 * kPi * static_cast<double>(i) / 17.0)));
    }
    std::span<const int16_t> a(full.data(), 64);
    std::span<const int16_t> b(full.data() + 64, 64);

    // Seam region (idx0 = 48..63) with next_buf must match contiguous full[idx0]
    for (size_t i = 48; i < 64; ++i) {
        const float split_s = tbl.sample_mono(a, i, 0.63f, b);
        const float ref_s = tbl.sample_mono(full, i, 0.63f);
        EXPECT_TRUE(std::fabs(split_s - ref_s) < 1e-3f);
    }

    // Start boundary and end boundary without next_buf clamp cleanly on DC.
    std::vector<int16_t> dc(64, 8000);
    for (size_t i = 0; i < 16; ++i) {
        EXPECT_TRUE(std::fabs(tbl.sample_mono(dc, i, 0.37f) - 8000.0f) < 0.1f);
    }
    for (size_t i = 48; i < 64; ++i) {
        EXPECT_TRUE(std::fabs(tbl.sample_mono(dc, i, 0.5f) - 8000.0f) < 0.1f);
    }
}

LCS_TEST(stereo_channel_separation_and_seam) {
    const auto& tbl = lcs::audio::default_polyphase_sinc();
    std::vector<int16_t> a(128);
    std::vector<int16_t> b(128);
    for (size_t i = 0; i < 64; ++i) {
        a[i * 2] = 10000;
        a[i * 2 + 1] = -10000;
        b[i * 2] = 10000;
        b[i * 2 + 1] = -10000;
    }
    float l = 0.0f, r = 0.0f;
    tbl.sample_stereo(a, 32, 0.25f, l, r, b);
    EXPECT_TRUE(std::fabs(l - 10000.0f) < 0.1f);
    EXPECT_TRUE(std::fabs(r + 10000.0f) < 0.1f);

    tbl.sample_stereo(a, 63, 0.75f, l, r, b);
    EXPECT_TRUE(std::fabs(l - 10000.0f) < 0.1f);
    EXPECT_TRUE(std::fabs(r + 10000.0f) < 0.1f);
}

int main() {
    return ::lcs::test::run_all();
}
