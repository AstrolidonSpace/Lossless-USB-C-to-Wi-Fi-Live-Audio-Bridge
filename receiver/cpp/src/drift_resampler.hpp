#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "jitter_buffer.hpp"

namespace audio_bridge {

class AdaptiveDriftResampler {
public:
    AdaptiveDriftResampler(SequenceJitterBuffer& jb, double target_ms = 22.0)
        : jb_(jb),
          target_ms_(target_ms),
          ema_depth_ms_(target_ms),
          channels_(jb.channels()),
          hist_(4 * jb.channels(), 0.0f) {}

    void reset() {
        ema_depth_ms_ = target_ms_;
        integral_err_ = 0.0;
        rate_ratio_ = 1.0;
        phase_ = 0.0;
        channels_ = jb_.channels();
        hist_.assign(4 * channels_, 0.0f);
    }

    void pull_resampled(float* out, size_t output_frames) {
        if (jb_.channels() != channels_) {
            reset();
        }
        if (!jb_.is_primed()) {
            jb_.pop_frames(out, output_frames);
            return;
        }

        const double depth_ms = jb_.occupancy_ms();
        ema_depth_ms_ = 0.96 * ema_depth_ms_ + 0.04 * depth_ms;
        const double err = ema_depth_ms_ - target_ms_;
        integral_err_ = std::clamp(integral_err_ + err, -500.0, 500.0);

        constexpr double kp = 0.00018;
        constexpr double ki = 0.000015;
        const double delta = std::clamp(kp * err + ki * integral_err_, -0.003, 0.003);
        rate_ratio_ = 1.0 + delta;

        const double next_phase = phase_ + static_cast<double>(output_frames) * rate_ratio_;
        const size_t int_consume = static_cast<size_t>(std::floor(next_phase));
        const double last_pos = phase_ + static_cast<double>(output_frames - 1) * rate_ratio_;
        const size_t needed_total = std::max<size_t>(int_consume + 4, static_cast<size_t>(std::floor(last_pos)) + 4);

        const size_t have_frames = hist_.size() / channels_;
        if (have_frames < needed_total) {
            const size_t pull_n = needed_total - have_frames;
            const size_t old_sz = hist_.size();
            hist_.resize(old_sz + pull_n * channels_);
            jb_.pop_frames(hist_.data() + old_sz, pull_n);
        }

        for (size_t i = 0; i < output_frames; ++i) {
            const double pos = phase_ + static_cast<double>(i) * rate_ratio_;
            const size_t idx0 = static_cast<size_t>(std::floor(pos));
            const float t = static_cast<float>(pos - static_cast<double>(idx0));
            const float t2 = t * t;
            const float t3 = t2 * t;
            const size_t base = idx0 + 1;

            for (uint8_t c = 0; c < channels_; ++c) {
                const float ym1 = hist_[(base - 1) * channels_ + c];
                const float y0  = hist_[base * channels_ + c];
                const float y1  = hist_[(base + 1) * channels_ + c];
                const float y2  = hist_[(base + 2) * channels_ + c];
                out[i * channels_ + c] = 0.5f * (
                    (2.0f * y0) +
                    (-ym1 + y1) * t +
                    (2.0f * ym1 - 5.0f * y0 + 4.0f * y1 - y2) * t2 +
                    (-ym1 + 3.0f * y0 - 3.0f * y1 + y2) * t3
                );
            }
        }

        phase_ = next_phase - static_cast<double>(int_consume);
        if (int_consume > 0) {
            const size_t total_frames = hist_.size() / channels_;
            const size_t keep_from = std::min(int_consume, total_frames > 4 ? total_frames - 4 : 0);
            if (keep_from > 0) {
                hist_.erase(hist_.begin(), hist_.begin() + keep_from * channels_);
            }
        }
    }

    double ema_depth_ms() const { return ema_depth_ms_; }
    double drift_ppm() const { return (rate_ratio_ - 1.0) * 1'000'000.0; }

private:
    SequenceJitterBuffer& jb_;
    double target_ms_;
    double ema_depth_ms_;
    double integral_err_ = 0.0;
    double rate_ratio_ = 1.0;
    double phase_ = 0.0;
    uint8_t channels_;
    std::vector<float> hist_;
};

}  // namespace audio_bridge
