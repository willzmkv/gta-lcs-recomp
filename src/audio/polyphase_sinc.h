#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

namespace lcs::audio {

// Precomputed 64-phase x 32-tap Kaiser-windowed polyphase sinc resampler.
// Table size is 65 * 32 * 4 = 8.3 KB (fits comfortably in L1 data cache).
class PolyphaseSincTable {
public:
    static constexpr int kTaps = 32;
    static constexpr int kHalf = kTaps / 2;   // 16
    static constexpr int kLeft = kHalf - 1;   // 15 (taps span [idx0 - 15 .. idx0 + 16])
    static constexpr int kPhases = 64;

    explicit PolyphaseSincTable(double cutoff = 0.90, double beta = 8.0) {
        constexpr double kPi = std::numbers::pi;
        const double inv_i0_beta = 1.0 / bessel_i0(beta);
        const double clamped_cutoff = std::clamp(cutoff, 0.1, 1.0);

        for (int p = 0; p <= kPhases; ++p) {
            const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
            double row[kTaps]{};
            double sum = 0.0;
            for (int t = 0; t < kTaps; ++t) {
                const int k = t - kLeft;
                const double x = frac - static_cast<double>(k);
                const double norm = x / static_cast<double>(kHalf);
                if (std::fabs(norm) >= 1.0) {
                    row[t] = 0.0;
                    continue;
                }
                const double win = bessel_i0(beta * std::sqrt(1.0 - norm * norm)) * inv_i0_beta;
                const double sx = clamped_cutoff * x;
                const double sinc = (std::fabs(sx) < 1e-9) ? 1.0 : std::sin(kPi * sx) / (kPi * sx);
                row[t] = sinc * win;
                sum += row[t];
            }
            const double inv_sum = (sum != 0.0) ? (1.0 / sum) : 1.0;
            for (int t = 0; t < kTaps; ++t) {
                m_table[static_cast<size_t>(p)][static_cast<size_t>(t)] = static_cast<float>(row[t] * inv_sum);
            }
        }
    }

    float sample_mono(std::span<const int16_t> buf,
                      size_t idx0,
                      float frac,
                      std::span<const int16_t> next_buf = {}) const {
        if (buf.empty()) return 0.0f;
        const size_t total = buf.size();
        const float* w = phase_weights(frac);

        // Fast contiguous path: all 32 taps lie inside buf.
        if (idx0 >= static_cast<size_t>(kLeft) && idx0 + static_cast<size_t>(kHalf) < total) {
            const int16_t* base = buf.data() + (idx0 - static_cast<size_t>(kLeft));
            float acc = 0.0f;
            for (int t = 0; t < kTaps; ++t) {
                acc += static_cast<float>(base[t]) * w[t];
            }
            return acc;
        }

        // Boundary / buffer-seam path.
        const int64_t start = static_cast<int64_t>(idx0) - kLeft;
        const int64_t total_i = static_cast<int64_t>(total);
        const int64_t next_i = static_cast<int64_t>(next_buf.size());
        const int16_t first_s = buf[0];
        const int16_t last_s = buf[total - 1];
        float acc = 0.0f;
        for (int t = 0; t < kTaps; ++t) {
            const int64_t pos = start + t;
            int16_t s = 0;
            if (pos < 0) {
                s = first_s;
            } else if (pos < total_i) {
                s = buf[static_cast<size_t>(pos)];
            } else if (pos - total_i < next_i) {
                s = next_buf[static_cast<size_t>(pos - total_i)];
            } else {
                s = (next_i > 0) ? next_buf[static_cast<size_t>(next_i - 1)] : last_s;
            }
            acc += static_cast<float>(s) * w[t];
        }
        return acc;
    }

    void sample_stereo(std::span<const int16_t> buf,
                       size_t idx0,
                       float frac,
                       float& out_l,
                       float& out_r,
                       std::span<const int16_t> next_buf = {}) const {
        if (buf.size() < 2) {
            out_l = 0.0f;
            out_r = 0.0f;
            return;
        }
        const size_t total_frames = buf.size() / 2;
        const float* w = phase_weights(frac);

        // Fast contiguous path: all 32 stereo frames lie inside buf.
        if (idx0 >= static_cast<size_t>(kLeft) && idx0 + static_cast<size_t>(kHalf) < total_frames) {
            const int16_t* base = buf.data() + (idx0 - static_cast<size_t>(kLeft)) * 2;
            float acc_l = 0.0f;
            float acc_r = 0.0f;
            for (int t = 0; t < kTaps; ++t) {
                const float wt = w[t];
                acc_l += static_cast<float>(base[t * 2]) * wt;
                acc_r += static_cast<float>(base[t * 2 + 1]) * wt;
            }
            out_l = acc_l;
            out_r = acc_r;
            return;
        }

        // Boundary / buffer-seam path.
        const int64_t start = static_cast<int64_t>(idx0) - kLeft;
        const int64_t total_i = static_cast<int64_t>(total_frames);
        const int64_t next_frames = static_cast<int64_t>(next_buf.size() / 2);
        const int16_t first_l = buf[0], first_r = buf[1];
        const int16_t last_l = buf[(total_frames - 1) * 2], last_r = buf[(total_frames - 1) * 2 + 1];
        float acc_l = 0.0f;
        float acc_r = 0.0f;
        for (int t = 0; t < kTaps; ++t) {
            const int64_t pos = start + t;
            int16_t sl = 0, sr = 0;
            if (pos < 0) {
                sl = first_l;
                sr = first_r;
            } else if (pos < total_i) {
                sl = buf[static_cast<size_t>(pos) * 2];
                sr = buf[static_cast<size_t>(pos) * 2 + 1];
            } else if (pos - total_i < next_frames) {
                const size_t ni = static_cast<size_t>(pos - total_i);
                sl = next_buf[ni * 2];
                sr = next_buf[ni * 2 + 1];
            } else if (next_frames > 0) {
                const size_t ni = static_cast<size_t>(next_frames - 1);
                sl = next_buf[ni * 2];
                sr = next_buf[ni * 2 + 1];
            } else {
                sl = last_l;
                sr = last_r;
            }
            const float wt = w[t];
            acc_l += static_cast<float>(sl) * wt;
            acc_r += static_cast<float>(sr) * wt;
        }
        out_l = acc_l;
        out_r = acc_r;
    }

private:
    const float* phase_weights(float frac) const {
        const float clamped = std::clamp(frac, 0.0f, 1.0f);
        const int p = std::clamp(static_cast<int>(clamped * static_cast<float>(kPhases) + 0.5f), 0, kPhases);
        return m_table[static_cast<size_t>(p)].data();
    }

    static double bessel_i0(double x) {
        double sum = 1.0;
        double term = 1.0;
        const double half_x = 0.5 * x;
        for (int k = 1; k <= 25; ++k) {
            term *= (half_x / static_cast<double>(k)) * (half_x / static_cast<double>(k));
            sum += term;
            if (term < 1e-12 * sum) break;
        }
        return sum;
    }

    alignas(64) std::array<std::array<float, kTaps>, kPhases + 1> m_table{};
};

inline const PolyphaseSincTable& default_polyphase_sinc() {
    static const PolyphaseSincTable kTable(0.90, 8.0);
    return kTable;
}

} // namespace lcs::audio
