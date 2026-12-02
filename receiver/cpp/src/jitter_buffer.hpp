#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

namespace audio_bridge {

struct JitterStats {
    uint64_t packets_received = 0;
    uint64_t packets_reordered = 0;
    uint64_t packets_concealed = 0;
    uint64_t underruns = 0;
    uint64_t overruns = 0;
};

class SequenceJitterBuffer {
public:
    SequenceJitterBuffer(uint32_t sample_rate_hz = 44100,
                         uint8_t channels = 2,
                         double prebuffer_ms = 22.0,
                         double max_buffer_ms = 200.0,
                         size_t reorder_window = 8)
        : sample_rate_(sample_rate_hz),
          channels_(channels),
          prebuffer_ms_(prebuffer_ms),
          max_buffer_ms_(max_buffer_ms),
          reorder_window_(reorder_window) {
        reallocate_unlocked();
    }

    void reconfigure(uint32_t sample_rate_hz, uint8_t channels) {
        std::lock_guard<std::mutex> lk(mu_);
        if (sample_rate_hz == sample_rate_ && channels == channels_) return;
        sample_rate_ = sample_rate_hz;
        channels_ = channels;
        reallocate_unlocked();
    }

    void push_packet(uint32_t seq_num, const std::vector<float>& interleaved) {
        const size_t n_frames = interleaved.size() / channels_;
        if (n_frames == 0) return;

        std::lock_guard<std::mutex> lk(mu_);
        stats_.packets_received++;
        typical_pkt_frames_ = n_frames;

        if (!started_) {
            started_ = true;
            expected_seq_ = seq_num + 1U;
            push_frames_unlocked(interleaved.data(), n_frames);
            save_last_block_unlocked(interleaved.data(), n_frames);
            return;
        }

        const int32_t diff = static_cast<int32_t>(seq_num - expected_seq_);
        if (diff < 0) {
            return; /* Duplicate or late */
        }

        if (diff == 0) {
            push_frames_unlocked(interleaved.data(), n_frames);
            save_last_block_unlocked(interleaved.data(), n_frames);
            expected_seq_++;
            flush_pending_unlocked();
            return;
        }

        stats_.packets_reordered++;
        pending_[seq_num] = interleaved;

        if (diff > static_cast<int32_t>(reorder_window_ * 8)) {
            pending_.clear();
            expected_seq_ = seq_num + 1U;
            push_frames_unlocked(interleaved.data(), n_frames);
            return;
        }

        while (!pending_.empty()) {
            auto it = pending_.begin();
            uint32_t min_seq = it->first;
            int32_t min_diff = static_cast<int32_t>(min_seq - expected_seq_);
            for (auto p = pending_.begin(); p != pending_.end(); ++p) {
                int32_t d = static_cast<int32_t>(p->first - expected_seq_);
                if (d < min_diff) {
                    min_diff = d;
                    min_seq = p->first;
                }
            }
            if (min_diff <= static_cast<int32_t>(reorder_window_) &&
                pending_.size() <= reorder_window_) {
                break;
            }
            while (expected_seq_ != min_seq) {
                push_plc_unlocked(typical_pkt_frames_);
                stats_.packets_concealed++;
                expected_seq_++;
            }
            flush_pending_unlocked();
        }
    }

    size_t pop_frames(float* out, size_t n_frames) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!primed_ || available_frames_ == 0) {
            if (primed_ && available_frames_ == 0) {
                stats_.underruns++;
                primed_ = false;
            }
            std::fill(out, out + n_frames * channels_, 0.0f);
            return 0;
        }

        const size_t take = std::min(n_frames, available_frames_);
        for (size_t i = 0; i < take; ++i) {
            const size_t idx = (read_idx_ + i) % capacity_frames_;
            for (uint8_t c = 0; c < channels_; ++c) {
                out[i * channels_ + c] = ring_[idx * channels_ + c];
            }
        }
        read_idx_ = (read_idx_ + take) % capacity_frames_;
        available_frames_ -= take;

        if (take < n_frames) {
            stats_.underruns++;
            primed_ = false;
            std::fill(out + take * channels_, out + n_frames * channels_, 0.0f);
        }
        return take;
    }

    double occupancy_ms() const {
        std::lock_guard<std::mutex> lk(mu_);
        return (static_cast<double>(available_frames_) / static_cast<double>(sample_rate_)) * 1000.0;
    }

    bool is_primed() const {
        std::lock_guard<std::mutex> lk(mu_);
        return primed_;
    }

    uint32_t sample_rate() const { return sample_rate_; }
    uint8_t channels() const { return channels_; }

    JitterStats stats() const {
        std::lock_guard<std::mutex> lk(mu_);
        return stats_;
    }

private:
    void reallocate_unlocked() {
        capacity_frames_ = std::max<size_t>(1024, static_cast<size_t>((max_buffer_ms_ / 1000.0) * sample_rate_));
        prebuffer_frames_ = std::max<size_t>(64, static_cast<size_t>((prebuffer_ms_ / 1000.0) * sample_rate_));
        ring_.assign(capacity_frames_ * channels_, 0.0f);
        last_block_.assign(std::max<size_t>(1, static_cast<size_t>(0.005 * sample_rate_)) * channels_, 0.0f);
        write_idx_ = 0;
        read_idx_ = 0;
        available_frames_ = 0;
        started_ = false;
        primed_ = false;
        pending_.clear();
    }

    void push_frames_unlocked(const float* data, size_t n_frames) {
        if (n_frames > capacity_frames_) {
            data += (n_frames - capacity_frames_) * channels_;
            n_frames = capacity_frames_;
        }
        const size_t free_frames = capacity_frames_ - available_frames_;
        if (n_frames > free_frames) {
            const size_t drop = n_frames - free_frames;
            read_idx_ = (read_idx_ + drop) % capacity_frames_;
            available_frames_ -= drop;
            stats_.overruns++;
        }
        for (size_t i = 0; i < n_frames; ++i) {
            const size_t idx = (write_idx_ + i) % capacity_frames_;
            for (uint8_t c = 0; c < channels_; ++c) {
                ring_[idx * channels_ + c] = data[i * channels_ + c];
            }
        }
        write_idx_ = (write_idx_ + n_frames) % capacity_frames_;
        available_frames_ += n_frames;
        if (!primed_ && available_frames_ >= prebuffer_frames_) {
            primed_ = true;
        }
    }

    void save_last_block_unlocked(const float* data, size_t n_frames) {
        const size_t hist_frames = last_block_.size() / channels_;
        const size_t copy_frames = std::min(n_frames, hist_frames);
        const float* src = data + (n_frames - copy_frames) * channels_;
        std::copy(src, src + copy_frames * channels_, last_block_.data());
    }

    void push_plc_unlocked(size_t n_frames) {
        const size_t hist_frames = last_block_.size() / channels_;
        std::vector<float> plc(n_frames * channels_, 0.0f);
        for (size_t i = 0; i < n_frames; ++i) {
            const float env = 1.0f - 0.35f * (static_cast<float>(i) / static_cast<float>(n_frames));
            const size_t hi = i % hist_frames;
            for (uint8_t c = 0; c < channels_; ++c) {
                plc[i * channels_ + c] = last_block_[hi * channels_ + c] * env;
            }
        }
        push_frames_unlocked(plc.data(), n_frames);
    }

    void flush_pending_unlocked() {
        while (true) {
            auto it = pending_.find(expected_seq_);
            if (it == pending_.end()) break;
            const size_t n = it->second.size() / channels_;
            push_frames_unlocked(it->second.data(), n);
            save_last_block_unlocked(it->second.data(), n);
            pending_.erase(it);
            expected_seq_++;
        }
    }

    mutable std::mutex mu_;
    uint32_t sample_rate_;
    uint8_t channels_;
    double prebuffer_ms_;
    double max_buffer_ms_;
    size_t reorder_window_;

    size_t capacity_frames_ = 0;
    size_t prebuffer_frames_ = 0;
    size_t write_idx_ = 0;
    size_t read_idx_ = 0;
    size_t available_frames_ = 0;
    size_t typical_pkt_frames_ = 256;

    bool started_ = false;
    bool primed_ = false;
    uint32_t expected_seq_ = 0;

    std::vector<float> ring_;
    std::vector<float> last_block_;
    std::map<uint32_t, std::vector<float>> pending_;
    JitterStats stats_;
};

}  // namespace audio_bridge
