#pragma once
// AudioStreamer.hpp — Background decoding worker + double-banked lock-free stereo ring buffer.
//
// Thread-safety contract:
//   - Real-time audio thread calls ONLY `pop_for_mixer()` — 100% wait-free (zero locks, zero
//     allocations, zero file I/O, zero system calls).
//   - Script/control thread calls `request_track()` / `stop_playback()`.
//   - Dedicated background worker thread handles all file I/O, Media Foundation / WAV decoding,
//     and 48 kHz resampling into the inactive ring bank before publishing it atomically.

#include "AudioDecoder.hpp"
#include "RingBuffer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace custom_radio {

class AudioStreamer {
public:
    static constexpr uint32_t kPrebufferFrames = 12000u; // 250 ms at 48 kHz
    static constexpr uint32_t kDecodeChunk     = 2048u;  // ~42.6 ms per decode step
    static constexpr uint32_t kHighWaterFrames = 49152u; // 75% of 65536 (~1.02 s)

    using LogCallback      = std::function<void(bool is_warn, const std::string& msg)>;
    using DurationCallback = std::function<void(uint64_t epoch, size_t bank_idx, size_t track_idx, uint64_t duration_ms)>;

    struct DurationProbeJob {
        uint64_t     epoch     = 0u;
        size_t       bank_idx  = 0u;
        size_t       track_idx = 0u;
        std::wstring path;
    };

    AudioStreamer() = default;
    ~AudioStreamer() { shutdown(); }

    AudioStreamer(const AudioStreamer&) = delete;
    AudioStreamer& operator=(const AudioStreamer&) = delete;

    bool start(LogCallback log_cb = {})
    {
        if (running_.load(std::memory_order_acquire)) return true;
        log_cb_ = std::move(log_cb);
        shutdown_req_.store(false, std::memory_order_release);
        active_bank_.store(0u, std::memory_order_release);
        published_gen_.store(0u, std::memory_order_release);
        eof_gen_.store(0u, std::memory_order_release);
        error_gen_.store(0u, std::memory_order_release);
        last_opened_duration_ms_.store(0u, std::memory_order_release);
        last_opened_duration_gen_.store(0u, std::memory_order_release);
        active_probe_epoch_.store(0u, std::memory_order_release);
        if (!banks_) {
            banks_ = std::make_unique<BankPair>();
        }
        (*banks_)[0].reset_when_quiescent();
        (*banks_)[1].reset_when_quiescent();
        running_.store(true, std::memory_order_release);
        worker_ = std::thread(&AudioStreamer::worker_main, this);
        return true;
    }

    void shutdown()
    {
        if (!running_.exchange(false, std::memory_order_acq_rel)) return;
        published_gen_.store(0u, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            shutdown_req_.store(true, std::memory_order_release);
            req_gen_.fetch_add(1u, std::memory_order_acq_rel);
            req_path_.clear();
            req_offset_ms_ = 0u;
            active_probe_epoch_.fetch_add(1u, std::memory_order_acq_rel);
            probe_jobs_.clear();
            probe_cb_ = {};
        }
        req_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        // Bounded drain in case a straggler audio callback was still inside pop_for_mixer
        for (int i = 0; i < 100 && audio_in_flight_.load(std::memory_order_acquire) != 0u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (banks_ && audio_in_flight_.load(std::memory_order_acquire) == 0u) {
            (*banks_)[0].reset_when_quiescent();
            (*banks_)[1].reset_when_quiescent();
            banks_.reset();
        }
    }

    // Control thread: asynchronously begin decoding `path` under new `gen`, optionally seeking to `start_offset_ms`.
    void request_track(const std::wstring& path, uint64_t gen, uint64_t start_offset_ms = 0u)
    {
        if (!running_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            req_path_      = path;
            req_offset_ms_ = start_offset_ms;
            req_gen_.store(gen, std::memory_order_release);
        }
        req_cv_.notify_one();
    }

    // Control thread: replace queued background duration probes for `epoch` (ALWAYS clears
    // any stale jobs from earlier epochs even when `jobs` is empty).
    void enqueue_duration_probes(uint64_t epoch, std::vector<DurationProbeJob> jobs, DurationCallback cb)
    {
        if (!running_.load(std::memory_order_acquire)) return;
        const bool has_jobs = !jobs.empty();
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            active_probe_epoch_.store(epoch, std::memory_order_release);
            probe_jobs_ = std::move(jobs);
            probe_cb_   = has_jobs ? std::move(cb) : DurationCallback{};
        }
        if (has_jobs) {
            req_cv_.notify_one();
        }
    }

    // Control thread: asynchronously stop decoding (leaves mixer fade-out clean).
    void stop_playback(uint64_t stop_gen)
    {
        if (!running_.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            req_path_.clear();
            req_offset_ms_ = 0u;
            req_gen_.store(stop_gen, std::memory_order_release);
        }
        published_gen_.store(0u, std::memory_order_release);
        req_cv_.notify_one();
    }

    uint64_t published_generation() const noexcept
    {
        return published_gen_.load(std::memory_order_acquire);
    }

    uint64_t eof_generation() const noexcept
    {
        return eof_gen_.load(std::memory_order_acquire);
    }

    uint64_t error_generation() const noexcept
    {
        return error_gen_.load(std::memory_order_acquire);
    }

    uint64_t last_opened_duration_ms(uint64_t expected_gen) const noexcept
    {
        if (last_opened_duration_gen_.load(std::memory_order_acquire) != expected_gen) return 0u;
        return last_opened_duration_ms_.load(std::memory_order_acquire);
    }

    // Real-time audio thread ONLY: strictly wait-free, zero locks, zero allocs.
    // Returns number of frames popped (0..frames). Sets `out_eof = true` once the bank for
    // `expected_gen` is exhausted and marked EOF.
    uint32_t pop_for_mixer(float* out_l, float* out_r, uint32_t frames,
                           uint64_t expected_gen, bool& out_eof) noexcept
    {
        out_eof = false;
        if (expected_gen == 0u ||
            !running_.load(std::memory_order_acquire) ||
            published_gen_.load(std::memory_order_acquire) != expected_gen) {
            return 0u;
        }
        audio_in_flight_.fetch_add(1u, std::memory_order_acq_rel);
        uint32_t got = 0u;
        if (running_.load(std::memory_order_acquire) &&
            published_gen_.load(std::memory_order_acquire) == expected_gen &&
            banks_) {
            const uint32_t bank_idx = active_bank_.load(std::memory_order_acquire) & 1u;
            auto& bank = (*banks_)[bank_idx];
            if (bank.generation() == expected_gen) {
                got = bank.pop_planar(out_l, out_r, frames);
                if (got < frames && bank.is_eof() && bank.available_read() == 0u) {
                    out_eof = true;
                    eof_gen_.store(expected_gen, std::memory_order_release);
                }
            }
        }
        audio_in_flight_.fetch_sub(1u, std::memory_order_release);
        return got;
    }

private:
    void emit_log(bool is_warn, const std::string& msg)
    {
        if (log_cb_) log_cb_(is_warn, msg);
    }

    void worker_main()
    {
        MediaFoundationRuntime mf;
        std::string mf_err;
        if (!mf.init_on_worker_thread(mf_err)) {
            emit_log(true, "Media Foundation unavailable (" + mf_err + "); WAV-only fallback active");
        }

        std::vector<float> decode_buf(static_cast<size_t>(kDecodeChunk) * 2u);
        uint64_t handled_gen = 0u;

        while (!shutdown_req_.load(std::memory_order_acquire)) {
            std::wstring path;
            uint64_t target_gen    = 0u;
            uint64_t target_offset = 0u;
            bool     do_probe      = false;
            DurationProbeJob probe_job{};
            DurationCallback probe_cb;
            {
                std::unique_lock<std::mutex> lock(req_mutex_);
                req_cv_.wait(lock, [&]() {
                    return shutdown_req_.load(std::memory_order_acquire) ||
                           req_gen_.load(std::memory_order_acquire) != handled_gen ||
                           !probe_jobs_.empty();
                });
                if (shutdown_req_.load(std::memory_order_acquire)) break;
                if (req_gen_.load(std::memory_order_acquire) != handled_gen) {
                    target_gen    = req_gen_.load(std::memory_order_acquire);
                    path          = req_path_;
                    target_offset = req_offset_ms_;
                    handled_gen   = target_gen;
                } else if (!probe_jobs_.empty()) {
                    probe_job = std::move(probe_jobs_.back());
                    probe_jobs_.pop_back();
                    probe_cb = probe_cb_;
                    do_probe = true;
                }
            }

            if (do_probe) {
                if (probe_job.epoch != active_probe_epoch_.load(std::memory_order_acquire)) {
                    continue;
                }
                const uint64_t dur_ms = AudioDecoder::probe_duration_ms(mf, probe_job.path);
                if (dur_ms > 0u && probe_cb &&
                    probe_job.epoch == active_probe_epoch_.load(std::memory_order_acquire)) {
                    probe_cb(probe_job.epoch, probe_job.bank_idx, probe_job.track_idx, dur_ms);
                }
                continue;
            }

            if (path.empty() || target_gen == 0u) {
                published_gen_.store(0u, std::memory_order_release);
                continue;
            }

            auto should_abort = [&]() noexcept -> bool {
                return shutdown_req_.load(std::memory_order_acquire) ||
                       req_gen_.load(std::memory_order_acquire) != target_gen;
            };
            if (should_abort()) continue;

            AudioDecoder dec;
            std::string open_err;
            if (!dec.open(mf, path, open_err)) {
                if (!should_abort()) {
                    error_gen_.store(target_gen, std::memory_order_release);
                    emit_log(true, "decoder open failed: " + open_err);
                }
                continue;
            }

            const uint64_t opened_dur = dec.duration_ms();
            if (opened_dur > 0u) {
                last_opened_duration_ms_.store(opened_dur, std::memory_order_relaxed);
                last_opened_duration_gen_.store(target_gen, std::memory_order_release);
            }

            if (should_abort()) {
                dec.close();
                continue;
            }

            bool sought = false;
            if (target_offset > 0u) {
                if (dec.seek_ms(target_offset)) {
                    sought = true;
                } else {
                    emit_log(false, "stream seek unavailable; starting track from 0ms");
                }
            }

            if (should_abort()) {
                dec.close();
                continue;
            }

            // Prepare the INACTIVE bank so the audio thread can finish/fade out the old bank safely.
            const uint32_t cur_bank  = active_bank_.load(std::memory_order_acquire) & 1u;
            const uint32_t next_bank = 1u - cur_bank;
            for (int w = 0; w < 50 && audio_in_flight_.load(std::memory_order_acquire) != 0u; ++w) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            auto& bank = (*banks_)[next_bank];
            bank.begin_generation(target_gen);

            bool     published = false;
            bool     aborted   = false;
            uint64_t total_frames_decoded = 0u;

            while (!should_abort()) {
                // Backpressure: sleep briefly when buffer is >=75% full
                if (bank.available_read() >= kHighWaterFrames) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }

                const uint32_t got = dec.read_frames_48k(decode_buf.data(), kDecodeChunk, should_abort);
                if (should_abort()) {
                    aborted = true;
                    break;
                }
                if (got == 0u) {
                    if (total_frames_decoded == 0u && !sought && target_offset == 0u) {
                        error_gen_.store(target_gen, std::memory_order_release);
                        emit_log(true, "decoder produced 0 audio frames (corrupt or unsupported stream)");
                    } else {
                        // Either normal EOF after decoding audio, OR a seek landed near/past EOF on
                        // a healthy track: NEVER quarantine the track; signal clean EOF rollover!
                        bank.mark_eof();
                        if (!published) {
                            active_bank_.store(next_bank, std::memory_order_release);
                            published_gen_.store(target_gen, std::memory_order_release);
                            published = true;
                        }
                        if (total_frames_decoded == 0u) {
                            eof_gen_.store(target_gen, std::memory_order_release);
                        }
                    }
                    break;
                }
                total_frames_decoded += got;

                uint32_t pushed = 0u;
                while (pushed < got && !shutdown_req_.load(std::memory_order_acquire)) {
                    if (req_gen_.load(std::memory_order_acquire) != target_gen) {
                        aborted = true;
                        break;
                    }
                    const uint32_t n = bank.push_interleaved(
                        decode_buf.data() + static_cast<size_t>(pushed) * 2u,
                        got - pushed);
                    pushed += n;
                    if (pushed < got) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    }
                }
                if (aborted) break;

                if (!published && bank.available_read() >= kPrebufferFrames) {
                    active_bank_.store(next_bank, std::memory_order_release);
                    published_gen_.store(target_gen, std::memory_order_release);
                    published = true;
                }
            }

            dec.close();
        }

        mf.shutdown_on_worker_thread();
    }

    using BankPair = std::array<SpscStereoRingBuffer<65536u>, 2>;
    std::unique_ptr<BankPair>    banks_;
    std::atomic<uint32_t>        active_bank_{0u};
    std::atomic<uint64_t>        published_gen_{0u};
    std::atomic<uint64_t>        eof_gen_{0u};
    std::atomic<uint64_t>        error_gen_{0u};
    std::atomic<uint32_t>        audio_in_flight_{0u};

    std::atomic<bool>            running_{false};
    std::atomic<bool>            shutdown_req_{false};
    std::atomic<uint64_t>        req_gen_{0u};
    std::wstring                 req_path_;
    uint64_t                     req_offset_ms_ = 0u;
    std::atomic<uint64_t>        last_opened_duration_ms_{0u};
    std::atomic<uint64_t>        last_opened_duration_gen_{0u};
    std::atomic<uint64_t>        active_probe_epoch_{0u};
    std::vector<DurationProbeJob> probe_jobs_;
    DurationCallback             probe_cb_;
    std::mutex                   req_mutex_;
    std::condition_variable      req_cv_;
    std::thread                  worker_;
    LogCallback                  log_cb_;
};

} // namespace custom_radio
