#pragma once
// AudioDecoder.hpp — Background-thread audio decoder & 48 kHz stereo float32 resampler.
// Supports:
//   1. Built-in zero-dependency WAV decoder (PCM 8/16/24/32-bit int & IEEE float32, mono/stereo/
//      multichannel downmix, linear-interpolated resampling to 48,000 Hz stereo float32).
//   2. Windows Media Foundation (IMFSourceReader loaded strictly from <System32>\mfplat.dll &
//      <System32>\mfreadwrite.dll) for .mp3, .flac, .m4a, .aac, .wma, .wav, and (when system
//      MFTs are installed) .ogg / .opus, decoded directly to 48 kHz stereo float32.
// NEVER called from the real-time audio mixer thread.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propidl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <share.h>
#include <string>
#include <vector>

namespace custom_radio {

inline constexpr uint32_t kDecodeSampleRate = 48000u;
inline constexpr uint32_t kDecodeChannels   = 2u;

// ---- Built-in zero-dependency WAV decoder + 48 kHz stereo resampler ---------------------------

class WavDecoder {
public:
    WavDecoder() = default;
    ~WavDecoder() { close(); }

    WavDecoder(const WavDecoder&) = delete;
    WavDecoder& operator=(const WavDecoder&) = delete;

    bool open(const std::wstring& path, std::string& err_out)
    {
        close();
        file_ = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
        if (!file_) {
            err_out = "failed to open WAV file";
            return false;
        }

        long long actual_file_size = 0;
        if (_fseeki64(file_, 0, SEEK_END) == 0) {
            actual_file_size = _ftelli64(file_);
            if (actual_file_size < 0) actual_file_size = 0;
            (void)_fseeki64(file_, 0, SEEK_SET);
        }

        uint8_t riff[12] = {};
        if (std::fread(riff, 1, 12, file_) != 12 ||
            std::memcmp(riff, "RIFF", 4) != 0 ||
            std::memcmp(riff + 8, "WAVE", 4) != 0) {
            err_out = "not a RIFF/WAVE file";
            close();
            return false;
        }

        bool found_fmt  = false;
        bool found_data = false;

        while (!found_data) {
            uint8_t hdr[8] = {};
            if (std::fread(hdr, 1, 8, file_) != 8) break;
            uint32_t chunk_size = 0;
            std::memcpy(&chunk_size, hdr + 4, 4);

            if (std::memcmp(hdr, "fmt ", 4) == 0) {
                if (chunk_size < 16 || chunk_size > 1024) {
                    err_out = "invalid WAV fmt chunk size";
                    close();
                    return false;
                }
                std::vector<uint8_t> fmt(chunk_size);
                if (std::fread(fmt.data(), 1, chunk_size, file_) != chunk_size) {
                    err_out = "truncated WAV fmt chunk";
                    close();
                    return false;
                }
                uint16_t tag = 0, ch = 0, bits = 0, block_align = 0;
                uint32_t sr = 0;
                std::memcpy(&tag,         fmt.data() + 0,  2);
                std::memcpy(&ch,          fmt.data() + 2,  2);
                std::memcpy(&sr,          fmt.data() + 4,  4);
                std::memcpy(&block_align, fmt.data() + 12, 2);
                std::memcpy(&bits,        fmt.data() + 14, 2);

                if (tag == 0xFFFEu && chunk_size >= 40) {
                    // WAVE_FORMAT_EXTENSIBLE: check SubFormat GUID first 2 bytes (1=PCM, 3=IEEE_FLOAT)
                    std::memcpy(&tag, fmt.data() + 24, 2);
                }

                if ((tag != 1u && tag != 3u) || ch == 0u || ch > 8u || sr < 8000u || sr > 384000u) {
                    err_out = "unsupported WAV format/channels/rate";
                    close();
                    return false;
                }
                if (tag == 1u && bits != 8u && bits != 16u && bits != 24u && bits != 32u) {
                    err_out = "unsupported WAV PCM bit depth";
                    close();
                    return false;
                }
                if (tag == 3u && bits != 32u) {
                    err_out = "unsupported WAV float bit depth";
                    close();
                    return false;
                }
                const uint32_t expected_align = static_cast<uint32_t>(ch) * (bits / 8u);
                if (block_align < expected_align) {
                    err_out = "invalid WAV block_align";
                    close();
                    return false;
                }

                is_float_    = (tag == 3u);
                src_ch_      = ch;
                src_rate_    = sr;
                src_bits_    = bits;
                block_align_ = block_align;
                found_fmt    = true;
            } else if (std::memcmp(hdr, "data", 4) == 0) {
                data_start_offset_ = _ftelli64(file_);
                uint64_t clamped_bytes = chunk_size;
                if (data_start_offset_ >= 0 && actual_file_size >= data_start_offset_) {
                    const uint64_t avail_bytes = static_cast<uint64_t>(actual_file_size - data_start_offset_);
                    if (clamped_bytes > avail_bytes) clamped_bytes = avail_bytes;
                } else {
                    clamped_bytes = 0u;
                }
                data_bytes_total_     = clamped_bytes;
                data_bytes_remaining_ = clamped_bytes;
                found_data = true;
                break;
            } else {
                const uint64_t skip = static_cast<uint64_t>(chunk_size);
                if (_fseeki64(file_, static_cast<long long>(skip), SEEK_CUR) != 0) break;
            }
            if ((chunk_size & 1u) != 0u && !found_data) {
                (void)_fseeki64(file_, 1, SEEK_CUR);
            }
        }

        if (!found_fmt || !found_data || data_bytes_remaining_ < block_align_) {
            err_out = "missing WAV fmt or data chunk";
            close();
            return false;
        }

        ratio_ = static_cast<double>(src_rate_) / static_cast<double>(kDecodeSampleRate);
        src_pos_ = 0.0;
        src_buf_.clear();
        eof_file_ = false;
        if (block_align_ > 0u && src_rate_ > 0u) {
            const uint64_t total_frames = data_bytes_total_ / block_align_;
            duration_ms_ = (total_frames * 1000ull) / src_rate_;
        } else {
            duration_ms_ = 0u;
        }
        return true;
    }

    void close()
    {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
        src_buf_.clear();
        data_start_offset_    = 0;
        data_bytes_total_     = 0u;
        data_bytes_remaining_ = 0u;
        duration_ms_          = 0u;
        eof_file_ = true;
    }

    bool is_open() const noexcept { return file_ != nullptr; }
    uint32_t source_sample_rate() const noexcept { return src_rate_; }
    uint16_t source_channels() const noexcept { return src_ch_; }
    uint64_t duration_ms() const noexcept { return duration_ms_; }

    // Fast header-only WAV duration probe (returns 0 if not a valid PCM/float RIFF WAV).
    static uint64_t probe_duration_ms(const std::wstring& path)
    {
        WavDecoder tmp;
        std::string err;
        if (!tmp.open(path, err)) return 0u;
        return tmp.duration_ms();
    }

    // Seeks directly to `target_ms` inside the WAV data chunk. Clamps safely to valid frame range.
    bool seek_ms(uint64_t target_ms)
    {
        if (!file_ || block_align_ == 0u || src_rate_ == 0u || data_start_offset_ < 0) return false;
        const uint64_t total_frames = data_bytes_total_ / block_align_;
        if (total_frames == 0u) return false;
        // Overflow-safe ms -> frame conversion for any uint64_t target_ms.
        const uint64_t sr = static_cast<uint64_t>(src_rate_);
        const uint64_t whole_sec = target_ms / 1000ull;
        const uint64_t rem_ms    = target_ms % 1000ull;
        uint64_t target_frame = total_frames;
        if (whole_sec <= (std::numeric_limits<uint64_t>::max)() / sr) {
            const uint64_t sec_frames = whole_sec * sr;
            const uint64_t rem_frames = (rem_ms * sr) / 1000ull;
            if (sec_frames <= (std::numeric_limits<uint64_t>::max)() - rem_frames) {
                target_frame = sec_frames + rem_frames;
            }
        }
        if (target_frame >= total_frames) {
            target_frame = total_frames - 1u;
        }
        const uint64_t byte_off = target_frame * static_cast<uint64_t>(block_align_);
        if (_fseeki64(file_, data_start_offset_ + static_cast<long long>(byte_off), SEEK_SET) != 0) {
            return false;
        }
        data_bytes_remaining_ = data_bytes_total_ - byte_off;
        src_buf_.clear();
        src_pos_  = 0.0;
        eof_file_ = (data_bytes_remaining_ < block_align_);
        return true;
    }

    // Decodes up to `max_frames` of 48 kHz interleaved stereo float32 into `out_lr`.
    // Returns number of frames produced (0 indicates EOF).
    uint32_t read_frames_48k(float* out_lr, uint32_t max_frames)
    {
        if (!file_ || !out_lr || max_frames == 0u) return 0u;

        // Fast 1:1 path when source is already 48 kHz
        if (src_rate_ == kDecodeSampleRate) {
            return read_source_stereo(out_lr, max_frames);
        }

        uint32_t written = 0u;
        while (written < max_frames) {
            const size_t idx0 = static_cast<size_t>(src_pos_);
            const size_t idx1 = idx0 + 1u;

            // Ensure at least idx1 + 1 stereo frames exist in src_buf_
            while ((src_buf_.size() / 2u) <= idx1 && !eof_file_) {
                if (!refill_source_buffer(1024u)) break;
            }

            const size_t avail = src_buf_.size() / 2u;
            if (idx0 >= avail) break;

            const float frac = static_cast<float>(src_pos_ - static_cast<double>(idx0));
            const float l0 = src_buf_[idx0 * 2u];
            const float r0 = src_buf_[idx0 * 2u + 1u];
            const float l1 = (idx1 < avail) ? src_buf_[idx1 * 2u]      : l0;
            const float r1 = (idx1 < avail) ? src_buf_[idx1 * 2u + 1u] : r0;

            out_lr[written * 2u]      = l0 + (l1 - l0) * frac;
            out_lr[written * 2u + 1u] = r0 + (r1 - r0) * frac;
            ++written;
            src_pos_ += ratio_;

            // Compact consumed source frames periodically
            if (idx0 >= 512u) {
                const size_t drop = idx0;
                src_buf_.erase(src_buf_.begin(), src_buf_.begin() + static_cast<std::ptrdiff_t>(drop * 2u));
                src_pos_ -= static_cast<double>(drop);
            }
        }
        return written;
    }

private:
    bool refill_source_buffer(uint32_t frames)
    {
        const size_t old_size = src_buf_.size();
        src_buf_.resize(old_size + static_cast<size_t>(frames) * 2u);
        const uint32_t got = read_source_stereo(src_buf_.data() + old_size, frames);
        src_buf_.resize(old_size + static_cast<size_t>(got) * 2u);
        if (got == 0u) {
            eof_file_ = true;
            return false;
        }
        return true;
    }

    float decode_one_sample(const uint8_t* p) const noexcept
    {
        if (is_float_) {
            float v = 0.0f;
            std::memcpy(&v, p, 4);
            return std::isfinite(v) ? v : 0.0f;
        }
        switch (src_bits_) {
        case 8u:
            return (static_cast<float>(p[0]) - 128.0f) * (1.0f / 128.0f);
        case 16u: {
            int16_t s = 0;
            std::memcpy(&s, p, 2);
            return static_cast<float>(s) * (1.0f / 32768.0f);
        }
        case 24u: {
            int32_t s = static_cast<int32_t>(p[0]) |
                        (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            if ((s & 0x800000) != 0) s |= ~0xFFFFFF;
            return static_cast<float>(s) * (1.0f / 8388608.0f);
        }
        case 32u: {
            int32_t s = 0;
            std::memcpy(&s, p, 4);
            return static_cast<float>(static_cast<double>(s) / 2147483648.0);
        }
        default:
            return 0.0f;
        }
    }

    uint32_t read_source_stereo(float* out_lr, uint32_t max_frames)
    {
        if (!file_ || data_bytes_remaining_ < block_align_) {
            eof_file_ = true;
            return 0u;
        }
        const uint32_t max_by_data = static_cast<uint32_t>(data_bytes_remaining_ / block_align_);
        const uint32_t to_read = (std::min)(max_frames, max_by_data);
        if (to_read == 0u) {
            eof_file_ = true;
            return 0u;
        }

        const size_t bytes_needed = static_cast<size_t>(to_read) * block_align_;
        raw_scratch_.resize(bytes_needed);
        const size_t bytes_got = std::fread(raw_scratch_.data(), 1, bytes_needed, file_);
        const uint32_t frames_got = static_cast<uint32_t>(bytes_got / block_align_);
        data_bytes_remaining_ -= static_cast<uint64_t>(frames_got) * block_align_;
        if (frames_got == 0u) {
            eof_file_ = true;
            return 0u;
        }

        const uint32_t sample_bytes = src_bits_ / 8u;
        for (uint32_t i = 0u; i < frames_got; ++i) {
            const uint8_t* frame_ptr = raw_scratch_.data() + static_cast<size_t>(i) * block_align_;
            if (src_ch_ == 1u) {
                const float m = decode_one_sample(frame_ptr);
                out_lr[i * 2u]      = m;
                out_lr[i * 2u + 1u] = m;
            } else if (src_ch_ == 2u) {
                out_lr[i * 2u]      = decode_one_sample(frame_ptr);
                out_lr[i * 2u + 1u] = decode_one_sample(frame_ptr + sample_bytes);
            } else {
                // ITU-R BS.775 style multichannel -> stereo fold-down (preserves center vocals & surrounds)
                float l = decode_one_sample(frame_ptr);
                float r = decode_one_sample(frame_ptr + sample_bytes);
                float norm = 1.0f;
                if (src_ch_ >= 3u) {
                    const float c = decode_one_sample(frame_ptr + sample_bytes * 2u) * 0.70710678f;
                    l += c;
                    r += c;
                    norm += 0.70710678f;
                }
                if (src_ch_ >= 6u) {
                    // Standard 5.1 layout: FL(0) FR(1) FC(2) LFE(3) BL/SL(4) BR/SR(5)
                    l += decode_one_sample(frame_ptr + sample_bytes * 4u) * 0.5f;
                    r += decode_one_sample(frame_ptr + sample_bytes * 5u) * 0.5f;
                    norm += 0.5f;
                } else if (src_ch_ >= 4u) {
                    // Quad / 4ch layout: FL(0) FR(1) RL(2) RR(3) — already added ch2 above; keep safe norm
                    r += decode_one_sample(frame_ptr + sample_bytes * 3u) * 0.5f;
                    norm += 0.5f;
                }
                const float inv = 1.0f / norm;
                out_lr[i * 2u]      = l * inv;
                out_lr[i * 2u + 1u] = r * inv;
            }
        }
        return frames_got;
    }

    FILE*                file_                 = nullptr;
    bool                 is_float_             = false;
    uint16_t             src_ch_               = 2u;
    uint32_t             src_rate_             = kDecodeSampleRate;
    uint16_t             src_bits_             = 16u;
    uint16_t             block_align_          = 4u;
    long long            data_start_offset_    = 0;
    uint64_t             data_bytes_total_     = 0u;
    uint64_t             data_bytes_remaining_ = 0u;
    uint64_t             duration_ms_          = 0u;
    bool                 eof_file_             = true;
    double               ratio_                = 1.0;
    double               src_pos_              = 0.0;
    std::vector<float>   src_buf_;
    std::vector<uint8_t> raw_scratch_;
};

// ---- Windows Media Foundation dynamic loader + 48 kHz stereo float32 decoder ------------------

class MediaFoundationRuntime {
public:
    using MFStartupFn               = HRESULT(STDAPICALLTYPE*)(ULONG, DWORD);
    using MFShutdownFn              = HRESULT(STDAPICALLTYPE*)();
    using MFCreateMediaTypeFn       = HRESULT(STDAPICALLTYPE*)(IMFMediaType**);
    using MFCreateSourceReaderUrlFn = HRESULT(STDAPICALLTYPE*)(LPCWSTR, IMFAttributes*, IMFSourceReader**);

    bool init_on_worker_thread(std::string& err_out)
    {
        if (ready_) return true;

        const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr_co)) {
            com_owned_ = true;
        } else if (hr_co != RPC_E_CHANGED_MODE) {
            err_out = "CoInitializeEx failed";
            return false;
        }

        // Load MF DLLs strictly from System32 (never game/working dir).
        wchar_t sysdir[MAX_PATH] = {};
        const UINT slen = GetSystemDirectoryW(sysdir, static_cast<UINT>(std::size(sysdir)));
        if (slen == 0 || slen >= std::size(sysdir) - 24) {
            err_out = "GetSystemDirectoryW failed";
            shutdown_on_worker_thread();
            return false;
        }

        const std::wstring mfplat_path = std::wstring(sysdir, slen) + L"\\mfplat.dll";
        const std::wstring mfread_path = std::wstring(sysdir, slen) + L"\\mfreadwrite.dll";

        mfplat_mod_ = LoadLibraryW(mfplat_path.c_str());
        mfread_mod_ = LoadLibraryW(mfread_path.c_str());
        if (!mfplat_mod_ || !mfread_mod_) {
            err_out = "mfplat.dll or mfreadwrite.dll unavailable";
            shutdown_on_worker_thread();
            return false;
        }

        fn_startup_     = reinterpret_cast<MFStartupFn>(GetProcAddress(mfplat_mod_, "MFStartup"));
        fn_shutdown_    = reinterpret_cast<MFShutdownFn>(GetProcAddress(mfplat_mod_, "MFShutdown"));
        fn_create_type_ = reinterpret_cast<MFCreateMediaTypeFn>(GetProcAddress(mfplat_mod_, "MFCreateMediaType"));
        fn_create_rdr_  = reinterpret_cast<MFCreateSourceReaderUrlFn>(GetProcAddress(mfread_mod_, "MFCreateSourceReaderFromURL"));
        if (!fn_startup_ || !fn_shutdown_ || !fn_create_type_ || !fn_create_rdr_) {
            err_out = "MF exports missing";
            shutdown_on_worker_thread();
            return false;
        }

        const HRESULT hr_mf = fn_startup_(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(hr_mf)) {
            err_out = "MFStartup failed";
            shutdown_on_worker_thread();
            return false;
        }
        mf_started_ = true;
        ready_ = true;
        return true;
    }

    void shutdown_on_worker_thread()
    {
        if (mf_started_ && fn_shutdown_) {
            fn_shutdown_();
        }
        mf_started_ = false;
        ready_ = false;
        fn_startup_ = nullptr;
        fn_shutdown_ = nullptr;
        fn_create_type_ = nullptr;
        fn_create_rdr_ = nullptr;
        if (mfread_mod_) {
            FreeLibrary(mfread_mod_);
            mfread_mod_ = nullptr;
        }
        if (mfplat_mod_) {
            FreeLibrary(mfplat_mod_);
            mfplat_mod_ = nullptr;
        }
        if (com_owned_) {
            CoUninitialize();
            com_owned_ = false;
        }
    }

    bool ready() const noexcept { return ready_; }
    MFCreateMediaTypeFn create_media_type() const noexcept { return fn_create_type_; }
    MFCreateSourceReaderUrlFn create_source_reader() const noexcept { return fn_create_rdr_; }

private:
    HMODULE                   mfplat_mod_     = nullptr;
    HMODULE                   mfread_mod_     = nullptr;
    MFStartupFn               fn_startup_     = nullptr;
    MFShutdownFn              fn_shutdown_    = nullptr;
    MFCreateMediaTypeFn       fn_create_type_ = nullptr;
    MFCreateSourceReaderUrlFn fn_create_rdr_  = nullptr;
    bool                      com_owned_      = false;
    bool                      mf_started_     = false;
    bool                      ready_          = false;
};

// Sample-accurate pre-roll trimmer for Media Foundation seeks.
// Distinguishes normal keyframe/seektable snaps (within kMaxPrerollTrimHns, <= 15s) from
// VBR MP3 / FLAC seek-to-0 fallbacks where MF snaps far before target_hns:
// on the VERY FIRST sample after a seek, if (target_hns - sample_ts_hns) > kMaxPrerollTrimHns,
// immediately disarms trimming with 0 frames discarded so playback starts cleanly from 0:00
// (or the actual landed keyframe) instead of discarding 15s and starting awkwardly at 0:15!
struct SeekPrerollTrimmer {
    static constexpr uint64_t kMaxPrerollTrimSec    = 15ull;
    static constexpr uint64_t kMaxPrerollTrimHns    = kMaxPrerollTrimSec * 10000000ull;
    static constexpr uint64_t kMaxPrerollTrimFrames = static_cast<uint64_t>(kDecodeSampleRate) * kMaxPrerollTrimSec;

    struct StepResult {
        size_t skip_frames     = 0u;
        bool   trimmed_all     = false;
        bool   fell_back_early = false;
    };

    void reset() noexcept
    {
        target_hns_       = 0;
        trimmed_frames_   = 0u;
        last_ts_hns_      = -1;
        stuck_ts_count_   = 0u;
        first_sample_     = false;
        fell_back_        = false;
        actual_start_ms_  = 0u;
        has_actual_start_ = false;
    }

    void arm(LONGLONG target_hns) noexcept
    {
        reset();
        if (target_hns > 0) {
            target_hns_   = target_hns;
            first_sample_ = true;
        }
    }

    void mark_seek_failed() noexcept
    {
        reset();
        fell_back_        = true;
        actual_start_ms_  = 0u;
        has_actual_start_ = true;
    }

    bool     is_armed() const noexcept         { return target_hns_ > 0; }
    bool     fell_back() const noexcept        { return fell_back_; }
    bool     has_actual_start() const noexcept { return has_actual_start_; }
    uint64_t actual_start_ms() const noexcept  { return actual_start_ms_; }

    StepResult process_sample(LONGLONG sample_ts_hns, size_t frames) noexcept
    {
        StepResult res{};
        if (target_hns_ <= 0 || frames == 0u) return res;

        if (sample_ts_hns < 0) {
            target_hns_         = 0;
            first_sample_       = false;
            fell_back_          = true;
            actual_start_ms_    = 0u;
            has_actual_start_   = true;
            res.fell_back_early = true;
            return res;
        }

        const uint64_t ts_u  = static_cast<uint64_t>(sample_ts_hns);
        const uint64_t tgt_u = static_cast<uint64_t>(target_hns_);

        // First-sample seek-to-0 / distant-keyframe guard: abort BEFORE trimming a single frame
        // when the gap exceeds our trim budget (prevents burning 15s and playing from 0:15!).
        if (first_sample_) {
            first_sample_ = false;
            if (ts_u < tgt_u && (tgt_u - ts_u) > kMaxPrerollTrimHns) {
                target_hns_         = 0;
                fell_back_          = true;
                actual_start_ms_    = ts_u / 10000ull;
                has_actual_start_   = true;
                res.fell_back_early = true;
                return res;
            }
        }

        if (last_ts_hns_ >= 0 && sample_ts_hns <= last_ts_hns_) {
            if (++stuck_ts_count_ >= 4u) {
                target_hns_         = 0;
                fell_back_          = true;
                actual_start_ms_    = ts_u / 10000ull;
                has_actual_start_   = true;
                res.fell_back_early = true;
                return res;
            }
        } else {
            stuck_ts_count_ = 0u;
        }

        if (trimmed_frames_ >= kMaxPrerollTrimFrames) {
            target_hns_         = 0;
            fell_back_          = true;
            actual_start_ms_    = ts_u / 10000ull;
            has_actual_start_   = true;
            res.fell_back_early = true;
            return res;
        }

        if (ts_u < tgt_u) {
            const uint64_t frames_u = static_cast<uint64_t>(frames);
            const uint64_t dur_hns_u = (frames_u <= ((std::numeric_limits<uint64_t>::max)() / 10000000ull))
                ? ((frames_u * 10000000ull) / kDecodeSampleRate)
                : (std::numeric_limits<uint64_t>::max)();
            const uint64_t diff_hns = tgt_u - ts_u;
            if (dur_hns_u <= diff_hns) {
                res.skip_frames  = frames;
                res.trimmed_all  = true;
                trimmed_frames_ += frames_u;
                last_ts_hns_     = sample_ts_hns;
            } else {
                const uint64_t sec_f  = (diff_hns / 10000000ull) * kDecodeSampleRate;
                const uint64_t rem_f  = ((diff_hns % 10000000ull) * kDecodeSampleRate) / 10000000ull;
                const uint64_t skip_u = sec_f + rem_f;
                res.skip_frames       = (skip_u > frames_u) ? frames : static_cast<size_t>(skip_u);
                target_hns_           = 0;
                actual_start_ms_      = tgt_u / 10000ull;
                has_actual_start_     = true;
            }
        } else {
            target_hns_       = 0;
            actual_start_ms_  = ts_u / 10000ull;
            has_actual_start_ = true;
        }
        return res;
    }

private:
    LONGLONG target_hns_       = 0;
    uint64_t trimmed_frames_   = 0u;
    LONGLONG last_ts_hns_      = -1;
    uint32_t stuck_ts_count_   = 0u;
    bool     first_sample_     = false;
    bool     fell_back_        = false;
    uint64_t actual_start_ms_  = 0u;
    bool     has_actual_start_ = false;
};

class MfDecoder {
public:
    MfDecoder() = default;
    ~MfDecoder() { close(); }

    MfDecoder(const MfDecoder&) = delete;
    MfDecoder& operator=(const MfDecoder&) = delete;

    bool open(MediaFoundationRuntime& rt, const std::wstring& path, std::string& err_out)
    {
        close();
        if (!rt.ready()) {
            err_out = "Media Foundation runtime not initialized";
            return false;
        }

        HRESULT hr = rt.create_source_reader()(path.c_str(), nullptr, &reader_);
        if (FAILED(hr) || !reader_) {
            err_out = "MFCreateSourceReaderFromURL failed";
            close();
            return false;
        }

        // Disable all streams except first audio stream
        reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        hr = reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
        if (FAILED(hr)) {
            err_out = "no audio stream found in file";
            close();
            return false;
        }

        // Request 48 kHz, 2-channel, 32-bit IEEE float PCM directly from MF resampler/decoder
        IMFMediaType* out_type = nullptr;
        hr = rt.create_media_type()(&out_type);
        if (FAILED(hr) || !out_type) {
            err_out = "MFCreateMediaType failed";
            close();
            return false;
        }

        hr = out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        if (SUCCEEDED(hr)) hr = out_type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        if (SUCCEEDED(hr)) hr = out_type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kDecodeChannels);
        if (SUCCEEDED(hr)) hr = out_type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kDecodeSampleRate);
        if (SUCCEEDED(hr)) hr = out_type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32u);
        if (SUCCEEDED(hr)) hr = out_type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kDecodeChannels * 4u);
        if (SUCCEEDED(hr)) hr = out_type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kDecodeSampleRate * kDecodeChannels * 4u);

        if (SUCCEEDED(hr)) {
            hr = reader_->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, out_type);
        }
        out_type->Release();

        if (FAILED(hr)) {
            err_out = "MF cannot convert stream to 48kHz stereo float32 (codec missing?)";
            close();
            return false;
        }

        // Confirm actual negotiated output type
        IMFMediaType* actual = nullptr;
        hr = reader_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &actual);
        if (SUCCEEDED(hr) && actual) {
            UINT32 sr = 0, ch = 0, bits = 0;
            actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
            actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
            actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
            actual->Release();
            if (sr != kDecodeSampleRate || ch != kDecodeChannels || bits != 32u) {
                err_out = "MF negotiated unexpected output format";
                close();
                return false;
            }
        }

        // Query exact presentation duration via MF_PD_DURATION (100-ns units -> ms).
        duration_ms_ = query_reader_duration_ms(reader_);

        leftover_.clear();
        leftover_pos_ = 0;
        preroll_.reset();
        eof_ = false;
        return true;
    }

    void close()
    {
        if (reader_) {
            reader_->Release();
            reader_ = nullptr;
        }
        leftover_.clear();
        leftover_pos_ = 0;
        duration_ms_  = 0u;
        preroll_.reset();
        eof_ = true;
    }

    bool     is_open() const noexcept           { return reader_ != nullptr; }
    uint64_t duration_ms() const noexcept       { return duration_ms_; }
    bool     seek_fell_back() const noexcept    { return preroll_.fell_back(); }
    uint64_t actual_seek_start_ms() const noexcept { return preroll_.actual_start_ms(); }

    static uint64_t query_reader_duration_ms(IMFSourceReader* reader)
    {
        if (!reader) return 0u;
        PROPVARIANT var;
        PropVariantInit(&var);
        uint64_t ms = 0u;
        const HRESULT hr = reader->GetPresentationAttribute(
            static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
            MF_PD_DURATION,
            &var);
        if (SUCCEEDED(hr)) {
            if (var.vt == VT_UI8) {
                ms = var.uhVal.QuadPart / 10000ull;
            } else if (var.vt == VT_I8 && var.hVal.QuadPart > 0) {
                ms = static_cast<uint64_t>(var.hVal.QuadPart) / 10000ull;
            }
        }
        PropVariantClear(&var);
        return ms;
    }

    static uint64_t probe_duration_ms(MediaFoundationRuntime& rt, const std::wstring& path)
    {
        if (!rt.ready()) return 0u;
        IMFSourceReader* reader = nullptr;
        const HRESULT hr = rt.create_source_reader()(path.c_str(), nullptr, &reader);
        if (FAILED(hr) || !reader) return 0u;
        const uint64_t ms = query_reader_duration_ms(reader);
        reader->Release();
        return ms;
    }

    // Seeks directly to `target_ms` via IMFSourceReader::SetCurrentPosition (100-ns units),
    // PLUS arms `preroll_` so bounded pre-roll before `target_ms` is trimmed sample-accurately,
    // while seek-to-0 fallbacks exceeding 15s immediately play from 0:00 (never 0:15!).
    bool seek_ms(uint64_t target_ms)
    {
        if (!reader_) return false;
        leftover_.clear();
        leftover_pos_ = 0;
        eof_          = false;
        preroll_.reset();

        uint64_t clamped_ms = target_ms;
        if (duration_ms_ > 0u) {
            if (duration_ms_ <= 500u) {
                clamped_ms = 0u; // Very short clip: seek cleanly to 0ms without hitting EOF tail.
            } else if (clamped_ms >= duration_ms_ - 250u) {
                clamped_ms = duration_ms_ - 250u;
            }
        }
        constexpr uint64_t kMaxHnsMs = static_cast<uint64_t>((std::numeric_limits<LONGLONG>::max)() / 10000LL);
        if (clamped_ms > kMaxHnsMs) {
            clamped_ms = kMaxHnsMs;
        }
        const LONGLONG target_hns = static_cast<LONGLONG>(clamped_ms) * 10000LL;
        PROPVARIANT pos;
        PropVariantInit(&pos);
        pos.vt = VT_I8;
        pos.hVal.QuadPart = target_hns;
        const HRESULT hr = reader_->SetCurrentPosition(GUID_NULL, pos);
        PropVariantClear(&pos);
        if (FAILED(hr)) {
            // Do NOT arm a potentially huge pre-roll trim when SetCurrentPosition failed; start from 0ms.
            preroll_.mark_seek_failed();
            return false;
        }
        if (target_hns > 0) {
            preroll_.arm(target_hns);
        }
        return true;
    }

    uint32_t read_frames_48k(float* out_lr, uint32_t max_frames)
    {
        return read_frames_48k(out_lr, max_frames, []() noexcept { return false; });
    }

    template <typename AbortFn>
    uint32_t read_frames_48k(float* out_lr, uint32_t max_frames, AbortFn&& should_abort)
    {
        if (!reader_ || !out_lr || max_frames == 0u) return 0u;
        uint32_t written = 0u;
        uint32_t empty_reads = 0u;
        constexpr uint32_t kMaxConsecutiveEmptyReads = 64u;

        while (written < max_frames) {
            if (should_abort()) break;

            const size_t avail_frames = (leftover_.size() - leftover_pos_) / 2u;
            if (avail_frames > 0u) {
                const uint32_t take = static_cast<uint32_t>((std::min<size_t>)(max_frames - written, avail_frames));
                std::memcpy(out_lr + static_cast<size_t>(written) * 2u,
                            leftover_.data() + leftover_pos_,
                            static_cast<size_t>(take) * 2u * sizeof(float));
                leftover_pos_ += static_cast<size_t>(take) * 2u;
                written += take;
                if (leftover_pos_ >= leftover_.size()) {
                    leftover_.clear();
                    leftover_pos_ = 0;
                }
                continue;
            }

            if (eof_) break;

            DWORD flags = 0;
            LONGLONG sample_ts_hns = 0;
            IMFSample* sample = nullptr;
            const HRESULT hr = reader_->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                0,
                nullptr,
                &flags,
                &sample_ts_hns,
                &sample);

            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
                if (sample) sample->Release();
                eof_ = true;
                break;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                // Re-confirm negotiated output type remains 48 kHz stereo float32
                IMFMediaType* cur = nullptr;
                bool format_ok = false;
                if (SUCCEEDED(reader_->GetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &cur)) && cur) {
                    UINT32 sr = 0, ch = 0, bits = 0;
                    cur->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr);
                    cur->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
                    cur->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
                    cur->Release();
                    format_ok = (sr == kDecodeSampleRate && ch == kDecodeChannels && bits == 32u);
                }
                if (!format_ok) {
                    if (sample) sample->Release();
                    eof_ = true;
                    break;
                }
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                if (sample) sample->Release();
                eof_ = true;
                break;
            }
            if (!sample) {
                if (++empty_reads >= kMaxConsecutiveEmptyReads) {
                    eof_ = true;
                    break;
                }
                continue;
            }

            bool got_audio = false;
            bool trimmed_preroll = false;
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* ptr = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&ptr, nullptr, &len)) && ptr && len >= 8u) {
                    const size_t frames = len / (sizeof(float) * 2u);
                    if (frames > 0u) {
                        size_t skip_frames = 0u;
                        if (preroll_.is_armed()) {
                            const auto pr = preroll_.process_sample(sample_ts_hns, frames);
                            skip_frames     = pr.skip_frames;
                            trimmed_preroll = pr.trimmed_all;
                        }
                        const size_t keep_frames = frames - skip_frames;
                        if (keep_frames > 0u) {
                            leftover_.resize(keep_frames * 2u);
                            std::memcpy(leftover_.data(),
                                        ptr + skip_frames * sizeof(float) * 2u,
                                        keep_frames * 2u * sizeof(float));
                            leftover_pos_ = 0;
                            got_audio = true;
                        }
                    }
                    buf->Unlock();
                }
                buf->Release();
            }
            sample->Release();

            if (got_audio || trimmed_preroll) {
                empty_reads = 0u;
            } else if (++empty_reads >= kMaxConsecutiveEmptyReads) {
                eof_ = true;
                break;
            }
        }

        return written;
    }

private:
    IMFSourceReader*   reader_       = nullptr;
    std::vector<float> leftover_;
    size_t             leftover_pos_ = 0;
    uint64_t           duration_ms_  = 0u;
    SeekPrerollTrimmer preroll_{};
    bool               eof_          = true;
};

// Unified decoder: built-in WAV for .wav (zero COM/MF latency), Media Foundation for everything else
// with WAV fallback if a misnamed file has a RIFF/WAVE header.
class AudioDecoder {
public:
    bool open(MediaFoundationRuntime& mf, const std::wstring& path, std::string& err_out)
    {
        close();
        const size_t dot = path.find_last_of(L'.');
        std::wstring ext = (dot != std::wstring::npos) ? path.substr(dot) : L"";
        for (wchar_t& ch : ext) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }

        if (ext == L".wav") {
            std::string wav_err;
            if (wav_.open(path, wav_err)) {
                mode_ = Mode::Wav;
                return true;
            }
            // Fall back to MF for compressed WAVs (e.g. ADPCM/MP3-in-WAV)
            if (mf.ready() && mf_.open(mf, path, err_out)) {
                mode_ = Mode::Mf;
                return true;
            }
            err_out = wav_err;
            return false;
        }

        if (mf.ready() && mf_.open(mf, path, err_out)) {
            mode_ = Mode::Mf;
            return true;
        }
        std::string wav_err;
        if (wav_.open(path, wav_err)) {
            mode_ = Mode::Wav;
            return true;
        }
        return false;
    }

    void close()
    {
        wav_.close();
        mf_.close();
        mode_ = Mode::None;
    }

    uint32_t read_frames_48k(float* out_lr, uint32_t max_frames)
    {
        if (mode_ == Mode::Wav) return wav_.read_frames_48k(out_lr, max_frames);
        if (mode_ == Mode::Mf)  return mf_.read_frames_48k(out_lr, max_frames);
        return 0u;
    }

    template <typename AbortFn>
    uint32_t read_frames_48k(float* out_lr, uint32_t max_frames, AbortFn&& should_abort)
    {
        if (should_abort()) return 0u;
        if (mode_ == Mode::Wav) return wav_.read_frames_48k(out_lr, max_frames);
        if (mode_ == Mode::Mf)  return mf_.read_frames_48k(out_lr, max_frames, should_abort);
        return 0u;
    }

    uint64_t duration_ms() const noexcept
    {
        if (mode_ == Mode::Wav) return wav_.duration_ms();
        if (mode_ == Mode::Mf)  return mf_.duration_ms();
        return 0u;
    }

    bool seek_ms(uint64_t target_ms)
    {
        if (mode_ == Mode::Wav) return wav_.seek_ms(target_ms);
        if (mode_ == Mode::Mf)  return mf_.seek_ms(target_ms);
        return false;
    }

    bool seek_fell_back() const noexcept
    {
        if (mode_ == Mode::Mf) return mf_.seek_fell_back();
        return false;
    }

    uint64_t actual_seek_start_ms() const noexcept
    {
        if (mode_ == Mode::Mf) return mf_.actual_seek_start_ms();
        return 0u;
    }

    static uint64_t probe_duration_ms(MediaFoundationRuntime& mf, const std::wstring& path)
    {
        const size_t dot = path.find_last_of(L'.');
        std::wstring ext = (dot != std::wstring::npos) ? path.substr(dot) : L"";
        for (wchar_t& ch : ext) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        if (ext == L".wav") {
            const uint64_t w = WavDecoder::probe_duration_ms(path);
            if (w > 0u) return w;
            return MfDecoder::probe_duration_ms(mf, path);
        }
        const uint64_t m = MfDecoder::probe_duration_ms(mf, path);
        if (m > 0u) return m;
        return WavDecoder::probe_duration_ms(path);
    }

    bool is_open() const noexcept { return mode_ != Mode::None; }

private:
    enum class Mode { None, Wav, Mf };
    Mode       mode_ = Mode::None;
    WavDecoder wav_;
    MfDecoder  mf_;
};

} // namespace custom_radio
