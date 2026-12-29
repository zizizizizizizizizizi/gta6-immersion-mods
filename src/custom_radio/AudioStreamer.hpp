#pragma once
// AudioStreamer.hpp — Multi-station background decoding worker + double-banked lock-free stereo
// ring buffers (v3.0.0).
//
// Thread-safety contract:
//   - Real-time audio thread calls ONLY `pop_for_mixer()` — 100% wait-free (zero locks, zero
//     allocations, zero file I/O, zero system calls).
//   - Script/control thread calls `request_track(slot, ...)` / `stop_playback(slot, ...)`.
//   - Single dedicated background worker thread multiplexes all `MaxSlots` (default 4) concurrent
//     station streams + background duration probes with priority ordering:
//       Pass A: newly requested track open/seek + 64 ms (3072-frame) fast prebuffer
//       Pass B: round-robin steady-state refill up to 1.02 s (49152-frame) high-water mark
//       Pass C: background duration probing ONLY when all active streams are full/idle.

#include "AudioDecoder.hpp"
#include "RingBuffer.hpp"

#include <array>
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

inline constexpr size_t kMaxActiveStreams = 4u;

template <size_t MaxSlots = kMaxActiveStreams>
class MultiAudioStreamer {
    static_assert(MaxSlots >= 1u && MaxSlots <= 8u, "MaxSlots must be in [1, 8]");

public:
    static constexpr size_t   kSlotCount            = MaxSlots;
    static constexpr uint32_t kPrebufferFrames      = 3072u;  // 64 ms (12 mix blocks) fast cold-start prebuffer
    static constexpr uint32_t kDecodeChunk          = 2048u;  // ~42.6 ms per decode step
    static constexpr uint32_t kPriorityRefillFloor  = 16384u; // ~341 ms guaranteed priority buffer floor before world opens
    static constexpr uint32_t kHighWaterFrames      = 49152u; // 75% of 65536 (~1.02 s)

    using LogCallback      = std::function<void(bool is_warn, const std::string& msg)>;
    using DurationCallback = std::function<void(uint64_t epoch, size_t bank_idx, size_t track_idx, uint64_t duration_ms)>;

    struct DurationProbeJob {
        uint64_t     epoch     = 0u;
        size_t       bank_idx  = 0u;
        size_t       track_idx = 0u;
        std::wstring path;
    };

    MultiAudioStreamer() = default;
    ~MultiAudioStreamer() { shutdown(); }

    MultiAudioStreamer(const MultiAudioStreamer&) = delete;
    MultiAudioStreamer& operator=(const MultiAudioStreamer&) = delete;

    bool start(LogCallback log_cb = {})
    {
        if (running_.load(std::memory_order_acquire)) return true;
        log_cb_ = std::move(log_cb);
        shutdown_req_.store(false, std::memory_order_release);
        active_probe_epoch_.store(0u, std::memory_order_release);

        if (!channels_) {
            channels_ = std::make_unique<ChannelArray>();
        }
        for (size_t i = 0; i < MaxSlots; ++i) {
            auto& ch = (*channels_)[i];
            ch.active_bank.store(0u, std::memory_order_release);
            ch.published_gen.store(0u, std::memory_order_release);
            ch.eof_gen.store(0u, std::memory_order_release);
            ch.error_gen.store(0u, std::memory_order_release);
            ch.last_opened_duration_ms.store(0u, std::memory_order_release);
            ch.last_opened_duration_gen.store(0u, std::memory_order_release);
            ch.seek_fallback_ms.store(0u, std::memory_order_release);
            ch.seek_fallback_gen.store(0u, std::memory_order_release);
            ch.pending_skip_frames.store(0u, std::memory_order_release);
            ch.is_priority.store(false, std::memory_order_release);
            ch.audio_in_flight.store(0u, std::memory_order_release);
            ch.req_gen.store(0u, std::memory_order_release);
            ch.req_path.clear();
            ch.req_offset_ms = 0u;
            ch.req_warm_from_gen = 0u;
            ch.banks[0].reset_when_quiescent();
            ch.banks[1].reset_when_quiescent();
        }
        warm_seeks_in_place_.store(0u, std::memory_order_release);

        running_.store(true, std::memory_order_release);
        worker_ = std::thread(&MultiAudioStreamer::worker_main, this);
        return true;
    }

    void shutdown()
    {
        if (!running_.exchange(false, std::memory_order_acq_rel)) return;
        if (channels_) {
            for (size_t i = 0; i < MaxSlots; ++i) {
                (*channels_)[i].published_gen.store(0u, std::memory_order_release);
            }
        }
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            shutdown_req_.store(true, std::memory_order_release);
            if (channels_) {
                for (size_t i = 0; i < MaxSlots; ++i) {
                    (*channels_)[i].req_gen.fetch_add(1u, std::memory_order_acq_rel);
                    (*channels_)[i].req_path.clear();
                    (*channels_)[i].req_offset_ms = 0u;
                    (*channels_)[i].req_warm_from_gen = 0u;
                    (*channels_)[i].pending_skip_frames.store(0u, std::memory_order_release);
                    (*channels_)[i].is_priority.store(false, std::memory_order_release);
                }
            }
            active_probe_epoch_.fetch_add(1u, std::memory_order_acq_rel);
            probe_jobs_.clear();
            probe_cb_ = {};
        }
        req_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        if (channels_) {
            bool any_in_flight = true;
            for (int iter = 0; iter < 100 && any_in_flight; ++iter) {
                any_in_flight = false;
                for (size_t i = 0; i < MaxSlots; ++i) {
                    if ((*channels_)[i].audio_in_flight.load(std::memory_order_acquire) != 0u) {
                        any_in_flight = true;
                        break;
                    }
                }
                if (any_in_flight) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            if (!any_in_flight) {
                for (size_t i = 0; i < MaxSlots; ++i) {
                    (*channels_)[i].banks[0].reset_when_quiescent();
                    (*channels_)[i].banks[1].reset_when_quiescent();
                }
                channels_.reset();
            }
        }
    }

    void request_track(size_t slot_idx,
                       const std::wstring& path,
                       uint64_t gen,
                       uint64_t start_offset_ms = 0u,
                       bool high_priority = false)
    {
        if (slot_idx >= MaxSlots || !running_.load(std::memory_order_acquire) || !channels_) return;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            auto& ch = (*channels_)[slot_idx];
            ch.req_path          = path;
            ch.req_offset_ms     = start_offset_ms;
            ch.req_warm_from_gen = 0u;
            ch.is_priority.store(high_priority, std::memory_order_release);
            ch.pending_skip_frames.store(0u, std::memory_order_release);
            ch.req_gen.store(gen, std::memory_order_release);
        }
        req_cv_.notify_one();
    }

    // Seeks an ALREADY-OPEN decoder in place without closing/reopening the file or codec MFT.
    // Falls back seamlessly to a normal open+seek if the decoder already closed (e.g. hit EOF).
    void request_warm_seek(size_t slot_idx,
                           const std::wstring& path,
                           uint64_t from_gen,
                           uint64_t new_gen,
                           uint64_t seek_ms,
                           bool high_priority = false)
    {
        if (slot_idx >= MaxSlots || !running_.load(std::memory_order_acquire) || !channels_) return;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            auto& ch = (*channels_)[slot_idx];
            ch.req_path          = path;
            ch.req_offset_ms     = seek_ms;
            ch.req_warm_from_gen = from_gen;
            ch.is_priority.store(high_priority, std::memory_order_release);
            ch.pending_skip_frames.store(0u, std::memory_order_release);
            ch.req_gen.store(new_gen, std::memory_order_release);
        }
        req_cv_.notify_one();
    }

    void set_slot_priority(size_t slot_idx, bool high_priority) noexcept
    {
        if (slot_idx >= MaxSlots || !channels_) return;
        (*channels_)[slot_idx].is_priority.store(high_priority, std::memory_order_release);
    }

    // Queues an O(1) wait-free skip-ahead on the audio consumer thread for an already-buffered
    // warm resume so playback jumps directly to live broadcast time with zero cold reopen and
    // zero permanent clock lag.
    void skip_buffered_frames(size_t slot_idx, uint64_t expected_gen, uint32_t frames) noexcept
    {
        if (slot_idx >= MaxSlots || !channels_ || expected_gen == 0u || frames == 0u) return;
        auto& ch = (*channels_)[slot_idx];
        if (ch.published_gen.load(std::memory_order_acquire) != expected_gen) return;
        ch.pending_skip_frames.store(frames, std::memory_order_release);
    }

    void stop_playback(size_t slot_idx, uint64_t stop_gen)
    {
        if (slot_idx >= MaxSlots || !running_.load(std::memory_order_acquire) || !channels_) return;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            auto& ch = (*channels_)[slot_idx];
            ch.req_path.clear();
            ch.req_offset_ms     = 0u;
            ch.req_warm_from_gen = 0u;
            ch.is_priority.store(false, std::memory_order_release);
            ch.pending_skip_frames.store(0u, std::memory_order_release);
            ch.req_gen.store(stop_gen, std::memory_order_release);
        }
        (*channels_)[slot_idx].published_gen.store(0u, std::memory_order_release);
        req_cv_.notify_one();
    }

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

    uint64_t published_generation(size_t slot_idx) const noexcept
    {
        if (slot_idx >= MaxSlots || !channels_) return 0u;
        return (*channels_)[slot_idx].published_gen.load(std::memory_order_acquire);
    }

    uint64_t eof_generation(size_t slot_idx) const noexcept
    {
        if (slot_idx >= MaxSlots || !channels_) return 0u;
        return (*channels_)[slot_idx].eof_gen.load(std::memory_order_acquire);
    }

    uint64_t error_generation(size_t slot_idx) const noexcept
    {
        if (slot_idx >= MaxSlots || !channels_) return 0u;
        return (*channels_)[slot_idx].error_gen.load(std::memory_order_acquire);
    }

    uint64_t last_opened_duration_ms(size_t slot_idx, uint64_t expected_gen) const noexcept
    {
        if (slot_idx >= MaxSlots || !channels_) return 0u;
        const auto& ch = (*channels_)[slot_idx];
        if (ch.last_opened_duration_gen.load(std::memory_order_acquire) != expected_gen) return 0u;
        return ch.last_opened_duration_ms.load(std::memory_order_acquire);
    }

    // Consumes any seek-to-0 / distant-keyframe fallback notification for `expected_gen`.
    bool consume_seek_fallback(size_t slot_idx, uint64_t expected_gen, uint64_t& out_actual_ms) noexcept
    {
        out_actual_ms = 0u;
        if (slot_idx >= MaxSlots || !channels_ || expected_gen == 0u) return false;
        auto& ch = (*channels_)[slot_idx];
        uint64_t exp = expected_gen;
        if (ch.seek_fallback_gen.compare_exchange_strong(exp, 0u, std::memory_order_acq_rel)) {
            out_actual_ms = ch.seek_fallback_ms.load(std::memory_order_acquire);
            return true;
        }
        return false;
    }

    uint64_t warm_seeks_in_place() const noexcept
    {
        return warm_seeks_in_place_.load(std::memory_order_acquire);
    }

    uint32_t buffered_frames(size_t slot_idx, uint64_t expected_gen) const noexcept
    {
        if (slot_idx >= MaxSlots || !channels_ || expected_gen == 0u) return 0u;
        const auto& ch = (*channels_)[slot_idx];
        if (ch.published_gen.load(std::memory_order_acquire) != expected_gen) return 0u;
        const uint32_t bidx = ch.active_bank.load(std::memory_order_acquire) & 1u;
        const auto& bank = ch.banks[bidx];
        return (bank.generation() == expected_gen) ? bank.available_read() : 0u;
    }

    // Real-time audio thread ONLY: strictly wait-free, zero locks, zero allocs.
    uint32_t pop_for_mixer(size_t slot_idx,
                           float* out_l,
                           float* out_r,
                           uint32_t frames,
                           uint64_t expected_gen,
                           bool& out_eof) noexcept
    {
        out_eof = false;
        if (slot_idx >= MaxSlots || expected_gen == 0u ||
            !running_.load(std::memory_order_acquire) || !channels_) {
            return 0u;
        }
        auto& ch = (*channels_)[slot_idx];
        if (ch.published_gen.load(std::memory_order_acquire) != expected_gen) {
            return 0u;
        }
        ch.audio_in_flight.fetch_add(1u, std::memory_order_acq_rel);
        uint32_t got = 0u;
        if (running_.load(std::memory_order_acquire) &&
            ch.published_gen.load(std::memory_order_acquire) == expected_gen) {
            const uint32_t bank_idx = ch.active_bank.load(std::memory_order_acquire) & 1u;
            auto& bank = ch.banks[bank_idx];
            if (bank.generation() == expected_gen) {
                const uint32_t skip = ch.pending_skip_frames.exchange(0u, std::memory_order_acq_rel);
                if (skip > 0u) {
                    const uint32_t avail = bank.available_read();
                    if (avail > frames) {
                        const uint32_t max_skip = avail - frames;
                        bank.discard_frames((skip < max_skip) ? skip : max_skip);
                    }
                }
                got = bank.pop_planar(out_l, out_r, frames);
                if (got < frames && bank.is_eof() && bank.available_read() == 0u) {
                    out_eof = true;
                    ch.eof_gen.store(expected_gen, std::memory_order_release);
                }
            }
        }
        ch.audio_in_flight.fetch_sub(1u, std::memory_order_release);
        return got;
    }

private:
    struct StreamChannel {
        std::array<SpscStereoRingBuffer<65536u>, 2> banks;
        std::atomic<uint32_t> active_bank{0u};
        std::atomic<uint64_t> published_gen{0u};
        std::atomic<uint64_t> eof_gen{0u};
        std::atomic<uint64_t> error_gen{0u};
        std::atomic<uint32_t> audio_in_flight{0u};
        std::atomic<uint64_t> last_opened_duration_ms{0u};
        std::atomic<uint64_t> last_opened_duration_gen{0u};
        std::atomic<uint64_t> seek_fallback_ms{0u};
        std::atomic<uint64_t> seek_fallback_gen{0u};
        std::atomic<uint32_t> pending_skip_frames{0u};
        std::atomic<bool>     is_priority{false};
        std::atomic<uint64_t> req_gen{0u};
        std::wstring          req_path;
        uint64_t              req_offset_ms     = 0u;
        uint64_t              req_warm_from_gen = 0u;
    };

    struct WorkerSlotState {
        AudioDecoder dec;
        std::wstring opened_path;
        uint64_t     handled_gen            = 0u;
        uint64_t     active_gen             = 0u;
        uint64_t     target_offset_ms       = 0u;
        uint32_t     write_bank             = 0u;
        bool         open                   = false;
        bool         published              = false;
        bool         sought                 = false;
        bool         seek_fallback_reported = false;
        uint64_t     total_frames_decoded   = 0u;
    };

    void emit_log(bool is_warn, const std::string& msg)
    {
        if (log_cb_) log_cb_(is_warn, msg);
    }

    bool decode_one_step(StreamChannel& ch,
                         WorkerSlotState& ws,
                         std::vector<float>& decode_buf)
    {
        if (!ws.open) return false;
        const uint64_t target_gen = ws.active_gen;
        auto should_abort = [&]() noexcept -> bool {
            return shutdown_req_.load(std::memory_order_acquire) ||
                   ch.req_gen.load(std::memory_order_acquire) != target_gen;
        };
        if (should_abort()) {
            if (shutdown_req_.load(std::memory_order_acquire)) {
                ws.dec.close();
                ws.open = false;
            }
            return false;
        }

        auto& bank = ch.banks[ws.write_bank];
        if (bank.available_read() >= kHighWaterFrames || bank.available_write() < kDecodeChunk) {
            return false;
        }

        const uint32_t got = ws.dec.read_frames_48k(decode_buf.data(), kDecodeChunk, should_abort);
        if (should_abort()) {
            if (shutdown_req_.load(std::memory_order_acquire)) {
                ws.dec.close();
                ws.open = false;
            }
            return false;
        }

        if (ws.sought && !ws.seek_fallback_reported && ws.dec.seek_fell_back()) {
            ws.seek_fallback_reported = true;
            ch.seek_fallback_ms.store(ws.dec.actual_seek_start_ms(), std::memory_order_relaxed);
            ch.seek_fallback_gen.store(target_gen, std::memory_order_release);
        }

        if (got == 0u) {
            ws.dec.close();
            ws.open = false;
            if (ws.total_frames_decoded == 0u && !ws.sought) {
                ch.error_gen.store(target_gen, std::memory_order_release);
                emit_log(true, "decoder produced 0 audio frames (corrupt or unsupported stream)");
            } else {
                bank.mark_eof();
                if (!ws.published) {
                    ch.active_bank.store(ws.write_bank, std::memory_order_release);
                    ch.published_gen.store(target_gen, std::memory_order_release);
                    ws.published = true;
                }
                if (ws.total_frames_decoded == 0u) {
                    ch.eof_gen.store(target_gen, std::memory_order_release);
                }
            }
            return true;
        }

        ws.total_frames_decoded += got;
        uint32_t pushed = 0u;
        while (pushed < got && !should_abort()) {
            const uint32_t n = bank.push_interleaved(
                decode_buf.data() + static_cast<size_t>(pushed) * 2u,
                got - pushed);
            pushed += n;
            if (pushed < got) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (should_abort()) {
            if (shutdown_req_.load(std::memory_order_acquire)) {
                ws.dec.close();
                ws.open = false;
            }
            return false;
        }

        if (!ws.published && bank.available_read() >= kPrebufferFrames) {
            ch.active_bank.store(ws.write_bank, std::memory_order_release);
            ch.published_gen.store(target_gen, std::memory_order_release);
            ws.published = true;
        }
        return true;
    }

    bool process_slot_request(size_t i,
                              MediaFoundationRuntime& mf,
                              WorkerSlotState& ws,
                              std::vector<float>& decode_buf)
    {
        auto& ch = (*channels_)[i];
        if (ch.req_gen.load(std::memory_order_acquire) == ws.handled_gen) return false;

        std::wstring path;
        uint64_t target_gen    = 0u;
        uint64_t target_offset = 0u;
        uint64_t warm_from_gen = 0u;
        {
            std::lock_guard<std::mutex> lock(req_mutex_);
            target_gen     = ch.req_gen.load(std::memory_order_acquire);
            path           = ch.req_path;
            target_offset  = ch.req_offset_ms;
            warm_from_gen  = ch.req_warm_from_gen;
            ws.handled_gen = target_gen;
        }

        auto should_abort = [&]() noexcept -> bool {
            return shutdown_req_.load(std::memory_order_acquire) ||
                   ch.req_gen.load(std::memory_order_acquire) != target_gen;
        };

        if (path.empty() || target_gen == 0u) {
            ws.dec.close();
            ws.opened_path.clear();
            ws.open                   = false;
            ws.published              = false;
            ws.sought                 = false;
            ws.seek_fallback_reported = false;
            ws.active_gen             = 0u;
            ws.target_offset_ms       = 0u;
            ws.total_frames_decoded   = 0u;
            ch.published_gen.store(0u, std::memory_order_release);
            return true;
        }

        if (should_abort()) return true;

        // Warm in-place seek fast path: reuse the already-open decoder without file/codec reopen!
        bool reused_open_decoder = false;
        if (warm_from_gen != 0u && ws.open && ws.active_gen == warm_from_gen && ws.opened_path == path) {
            if (ws.dec.seek_ms(target_offset)) {
                reused_open_decoder = true;
                ws.sought                 = (target_offset > 0u);
                ws.seek_fallback_reported = false;
                ws.published              = false;
                ws.total_frames_decoded   = 0u;
                warm_seeks_in_place_.fetch_add(1u, std::memory_order_relaxed);
            }
        }

        if (!reused_open_decoder) {
            ws.dec.close();
            ws.opened_path.clear();
            ws.open                   = false;
            ws.published              = false;
            ws.sought                 = false;
            ws.seek_fallback_reported = false;
            ws.active_gen             = 0u;
            ws.target_offset_ms       = 0u;
            ws.total_frames_decoded   = 0u;

            std::string open_err;
            if (!ws.dec.open(mf, path, open_err)) {
                if (!should_abort()) {
                    ch.error_gen.store(target_gen, std::memory_order_release);
                    emit_log(true, "decoder open failed: " + open_err);
                }
                return true;
            }
            ws.opened_path = path;

            const uint64_t opened_dur = ws.dec.duration_ms();
            if (opened_dur > 0u) {
                ch.last_opened_duration_ms.store(opened_dur, std::memory_order_relaxed);
                ch.last_opened_duration_gen.store(target_gen, std::memory_order_release);
            }

            if (should_abort()) {
                ws.dec.close();
                ws.opened_path.clear();
                return true;
            }

            if (target_offset > 0u) {
                if (ws.dec.seek_ms(target_offset)) {
                    ws.sought = true;
                } else {
                    ws.seek_fallback_reported = true;
                    ch.seek_fallback_ms.store(0u, std::memory_order_relaxed);
                    ch.seek_fallback_gen.store(target_gen, std::memory_order_release);
                    emit_log(false, "stream seek unavailable; starting track from 0ms");
                }
            }
            if (should_abort()) {
                ws.dec.close();
                ws.opened_path.clear();
                return true;
            }
        }

        const uint32_t cur_bank  = ch.active_bank.load(std::memory_order_acquire) & 1u;
        const uint32_t next_bank = 1u - cur_bank;
        for (int w = 0; w < 50 && ch.audio_in_flight.load(std::memory_order_acquire) != 0u; ++w) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ch.pending_skip_frames.store(0u, std::memory_order_release);
        ch.banks[next_bank].begin_generation(target_gen);

        ws.active_gen       = target_gen;
        ws.target_offset_ms = target_offset;
        ws.write_bank       = next_bank;
        ws.open             = true;

        // Fast initial prebuffer: decode until published (>=3072 frames = 64 ms) or EOF.
        while (ws.open && !ws.published && !should_abort()) {
            if (!decode_one_step(ch, ws, decode_buf)) break;
        }
        return true;
    }

    void worker_main()
    {
        MediaFoundationRuntime mf;
        std::string mf_err;
        if (!mf.init_on_worker_thread(mf_err)) {
            emit_log(true, "Media Foundation unavailable (" + mf_err + "); WAV-only fallback active");
        }

        std::vector<float> decode_buf(static_cast<size_t>(kDecodeChunk) * 2u);
        std::array<WorkerSlotState, MaxSlots> wstate{};

        while (!shutdown_req_.load(std::memory_order_acquire)) {
            bool did_work = false;

            // Pass A1 (strict highest priority): handle ALL pending player/priority slot requests FIRST!
            for (size_t i = 0; i < MaxSlots && !shutdown_req_.load(std::memory_order_acquire); ++i) {
                if (!(*channels_)[i].is_priority.load(std::memory_order_acquire)) continue;
                if (process_slot_request(i, mf, wstate[i], decode_buf)) {
                    did_work = true;
                }
            }

            // Pass B1: ensure priority (player) slots have >= kPriorityRefillFloor (~341ms)
            // buffered BEFORE any passing NPC world slot can block the worker on a cold open!
            for (size_t i = 0; i < MaxSlots && !shutdown_req_.load(std::memory_order_acquire); ++i) {
                auto& ch = (*channels_)[i];
                auto& ws = wstate[i];
                if (!ws.open || !ch.is_priority.load(std::memory_order_acquire)) continue;
                while (ws.open && !shutdown_req_.load(std::memory_order_acquire) &&
                       ch.banks[ws.write_bank].available_read() < kPriorityRefillFloor) {
                    if (!decode_one_step(ch, ws, decode_buf)) break;
                    did_work = true;
                }
            }

            // Pass A2: service AT MOST ONE non-priority (world/NPC) request per outer iteration,
            // then loop back immediately to Pass A1/B1 so player audio can NEVER be starved!
            bool handled_world_req = false;
            for (size_t i = 0; i < MaxSlots && !shutdown_req_.load(std::memory_order_acquire); ++i) {
                if ((*channels_)[i].is_priority.load(std::memory_order_acquire)) continue;
                if (process_slot_request(i, mf, wstate[i], decode_buf)) {
                    did_work = true;
                    handled_world_req = true;
                    break;
                }
            }
            if (handled_world_req) {
                continue;
            }

            // Pass B2: steady-state refill (priority slots first, then non-priority world slots).
            bool any_open = false;
            for (int prio_pass = 0; prio_pass < 2 && !shutdown_req_.load(std::memory_order_acquire); ++prio_pass) {
                const bool want_prio = (prio_pass == 0);
                for (size_t i = 0; i < MaxSlots && !shutdown_req_.load(std::memory_order_acquire); ++i) {
                    auto& ch = (*channels_)[i];
                    auto& ws = wstate[i];
                    if (!ws.open) continue;
                    if (ch.is_priority.load(std::memory_order_acquire) != want_prio) continue;
                    any_open = true;
                    if (decode_one_step(ch, ws, decode_buf)) {
                        did_work = true;
                    }
                }
            }

            if (did_work) {
                continue;
            }

            // If any slot received a new request (e.g. warm seek) while Pass B ran,
            // loop back to Pass A immediately before running a Pass C duration probe!
            bool any_pending_req = false;
            for (size_t i = 0; i < MaxSlots; ++i) {
                if ((*channels_)[i].req_gen.load(std::memory_order_acquire) != wstate[i].handled_gen) {
                    any_pending_req = true;
                    break;
                }
            }
            if (any_pending_req) {
                continue;
            }

            // Pass C: run ONE background duration probe only when all active streams are full/idle.
            DurationProbeJob probe_job{};
            DurationCallback probe_cb;
            bool has_probe = false;
            {
                std::lock_guard<std::mutex> lock(req_mutex_);
                if (!probe_jobs_.empty()) {
                    probe_job = std::move(probe_jobs_.back());
                    probe_jobs_.pop_back();
                    probe_cb  = probe_cb_;
                    has_probe = true;
                }
            }
            if (has_probe) {
                if (probe_job.epoch == active_probe_epoch_.load(std::memory_order_acquire)) {
                    const uint64_t dur_ms = AudioDecoder::probe_duration_ms(mf, probe_job.path);
                    if (dur_ms > 0u && probe_cb &&
                        probe_job.epoch == active_probe_epoch_.load(std::memory_order_acquire)) {
                        probe_cb(probe_job.epoch, probe_job.bank_idx, probe_job.track_idx, dur_ms);
                    }
                }
                continue;
            }

            // Wait cleanly until a new request/probe arrives or 5 ms elapses (for open streams).
            std::unique_lock<std::mutex> lock(req_mutex_);
            auto wake_pred = [&]() {
                if (shutdown_req_.load(std::memory_order_acquire)) return true;
                if (!probe_jobs_.empty()) return true;
                for (size_t i = 0; i < MaxSlots; ++i) {
                    if ((*channels_)[i].req_gen.load(std::memory_order_acquire) != wstate[i].handled_gen) {
                        return true;
                    }
                }
                return false;
            };
            if (any_open) {
                req_cv_.wait_for(lock, std::chrono::milliseconds(5), wake_pred);
            } else {
                req_cv_.wait(lock, wake_pred);
            }
        }

        for (auto& ws : wstate) {
            ws.dec.close();
        }
        mf.shutdown_on_worker_thread();
    }

    using ChannelArray = std::array<StreamChannel, MaxSlots>;
    std::unique_ptr<ChannelArray> channels_;
    std::atomic<bool>             running_{false};
    std::atomic<bool>             shutdown_req_{false};
    std::atomic<uint64_t>         active_probe_epoch_{0u};
    std::atomic<uint64_t>         warm_seeks_in_place_{0u};
    std::vector<DurationProbeJob> probe_jobs_;
    DurationCallback              probe_cb_;
    std::mutex                    req_mutex_;
    std::condition_variable       req_cv_;
    std::thread                   worker_;
    LogCallback                   log_cb_;
};

// Single-stream convenience wrapper (preserves 100% API compatibility with v1/v2 unit tests).
class AudioStreamer {
public:
    static constexpr uint32_t kPrebufferFrames = MultiAudioStreamer<1>::kPrebufferFrames;
    static constexpr uint32_t kDecodeChunk     = MultiAudioStreamer<1>::kDecodeChunk;
    static constexpr uint32_t kHighWaterFrames = MultiAudioStreamer<1>::kHighWaterFrames;

    using LogCallback      = MultiAudioStreamer<1>::LogCallback;
    using DurationCallback = MultiAudioStreamer<1>::DurationCallback;
    using DurationProbeJob = MultiAudioStreamer<1>::DurationProbeJob;

    bool start(LogCallback log_cb = {}) { return impl_.start(std::move(log_cb)); }
    void shutdown() { impl_.shutdown(); }
    void request_track(const std::wstring& path, uint64_t gen, uint64_t start_offset_ms = 0u)
    {
        impl_.request_track(0u, path, gen, start_offset_ms);
    }
    void enqueue_duration_probes(uint64_t epoch, std::vector<DurationProbeJob> jobs, DurationCallback cb)
    {
        impl_.enqueue_duration_probes(epoch, std::move(jobs), std::move(cb));
    }
    void stop_playback(uint64_t stop_gen) { impl_.stop_playback(0u, stop_gen); }
    uint64_t published_generation() const noexcept { return impl_.published_generation(0u); }
    uint64_t eof_generation() const noexcept { return impl_.eof_generation(0u); }
    uint64_t error_generation() const noexcept { return impl_.error_generation(0u); }
    uint64_t last_opened_duration_ms(uint64_t expected_gen) const noexcept
    {
        return impl_.last_opened_duration_ms(0u, expected_gen);
    }
    uint32_t pop_for_mixer(float* out_l, float* out_r, uint32_t frames,
                           uint64_t expected_gen, bool& out_eof) noexcept
    {
        return impl_.pop_for_mixer(0u, out_l, out_r, frames, expected_gen, out_eof);
    }

private:
    MultiAudioStreamer<1> impl_;
};

} // namespace custom_radio
