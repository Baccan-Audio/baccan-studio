// Baccan Tune: how rendered audio reaches the audio thread.
//
// A clip with pitch edits plays its own buffer with the processed stretches laid over it. The set of
// stretches is an immutable `TuneVersion`; the preview worker publishes new versions into the clip's
// `TuneSlot` with one atomic exchange, and the audio thread takes the newest one at the start of a
// block, crossfades from the old one and hands the old one to the graveyard. No locks, no
// allocation, no reference counting and no waiting on the audio thread.
#pragma once

#include "audio/graveyard.hpp"
#include "core/project_model.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace baccan::audio {

/// One processed stretch of a clip's buffer. Immutable once published.
struct TunePiece {
    std::size_t first = 0;
    std::vector<float> left;
    std::vector<float> right;
    std::uint64_t signature = 0; ///< of the render segment it came from

    [[nodiscard]] std::size_t end() const noexcept { return first + left.size(); }
};

/// What a clip plays at one moment. Immutable once published.
struct TuneVersion {
    /// Ordered and not overlapping; everything between them is the clip's buffer.
    std::vector<std::shared_ptr<const TunePiece>> pieces;
    /// A quick preview of the newest edit around the playhead, laid over `pieces` while the rest
    /// is still being rendered (null in a finished version). Faded in and out over `patch_fade`.
    std::shared_ptr<const TunePiece> patch;
    std::size_t patch_fade = 0;

    /// The sample at `frame` of `source` with this version over it. `cursor` is a hint that makes
    /// sequential reads cheap (start at 0; any value is safe). Returns false when the sample is the
    /// source's own.
    bool read(const core::AudioClipBuffer& source, std::size_t frame, std::size_t& cursor, float& left,
              float& right) const noexcept {
        bool processed = false;
        if (cursor >= pieces.size() || frame < pieces[cursor]->first || frame >= pieces[cursor]->end()) {
            // The last piece that starts at or before `frame`.
            std::size_t lo = 0;
            std::size_t hi = pieces.size();
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo) / 2;
                if (pieces[mid]->first <= frame) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            cursor = lo > 0 ? lo - 1 : 0;
        }
        if (cursor < pieces.size() && frame >= pieces[cursor]->first && frame < pieces[cursor]->end()) {
            const TunePiece& p = *pieces[cursor];
            left = p.left[frame - p.first];
            right = p.right[frame - p.first];
            processed = true;
        } else {
            left = source.samples_l[frame];
            right = source.samples_r[frame];
        }
        if (patch != nullptr && frame >= patch->first && frame < patch->end()) {
            const std::size_t in = frame - patch->first;
            const std::size_t out = patch->end() - 1 - frame;
            float w = 1.0F;
            if (patch_fade > 0) {
                w = std::min(1.0F, static_cast<float>(std::min(in, out) + 1) / static_cast<float>(patch_fade));
            }
            left += w * (patch->left[in] - left);
            right += w * (patch->right[in] - right);
            processed = true;
        }
        return processed;
    }
};

/// The live render of one clip. The buffer it covers never changes (a clip whose buffer changes gets
/// a new slot).
///
/// Threads: `publish` from any one non-real-time thread at a time; `begin_block_rt` / `read_rt` from
/// the audio thread only. The slot must be destroyed only when the audio thread no longer uses it
/// (the execution plan that holds it has been retired).
class TuneSlot {
public:
    static_assert(std::atomic<const TuneVersion*>::is_always_lock_free);

    explicit TuneSlot(std::shared_ptr<const core::AudioClipBuffer> source) noexcept : source_(std::move(source)) {}
    TuneSlot(const TuneSlot&) = delete;
    TuneSlot& operator=(const TuneSlot&) = delete;
    TuneSlot(TuneSlot&&) = delete;
    TuneSlot& operator=(TuneSlot&&) = delete;
    ~TuneSlot() {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        delete current_;
        delete previous_;
    }

    [[nodiscard]] const std::shared_ptr<const core::AudioClipBuffer>& source() const noexcept { return source_; }

    /// Non-RT, only before the audio thread can reach the slot: what it plays from its first block,
    /// without a crossfade (a clip that takes over audio another clip was already playing).
    void preset(std::unique_ptr<const TuneVersion> version) noexcept {
        delete current_;
        current_ = version.release();
    }

    /// Non-RT: offers the newest version. One that the audio thread never took is dropped.
    void publish(std::unique_ptr<const TuneVersion> version) noexcept {
        delete pending_.exchange(version.release(), std::memory_order_acq_rel);
    }

    /// RT, once per block before reading (further calls with the same `clock` do nothing). `clock`
    /// counts the engine's output frames; a swap crossfades over `fade_frames` of them.
    void begin_block_rt(std::uint64_t clock, std::uint32_t fade_frames, Graveyard& graveyard) noexcept {
        if (started_ && clock == clock_) {
            return;
        }
        started_ = true;
        clock_ = clock;
        if (fading_ && clock >= fade_start_ + fade_) {
            // A full graveyard queue keeps the old version for the next block: never freed here.
            if (previous_ == nullptr || graveyard.retire(const_cast<TuneVersion*>(previous_))) {
                previous_ = nullptr;
                fading_ = false;
            }
        }
        if (!fading_) { // a swap waits for the running crossfade, so nothing ever jumps
            if (const TuneVersion* next = pending_.exchange(nullptr, std::memory_order_acquire); next != nullptr) {
                previous_ = current_;
                current_ = next;
                fade_start_ = clock;
                fade_ = std::max<std::uint32_t>(fade_frames, 1U);
                fading_ = true;
            }
        }
    }

    /// RT: buffer frame `frame` as heard at block offset `offset`. `cursor` / `cursor_previous` are
    /// hints (start at 0).
    void read_rt(std::size_t frame, std::uint32_t offset, std::size_t& cursor, std::size_t& cursor_previous,
                 float& left, float& right) const noexcept {
        const core::AudioClipBuffer& src = *source_;
        bool processed = false;
        if (current_ != nullptr) {
            processed = current_->read(src, frame, cursor, left, right);
        } else {
            left = src.samples_l[frame];
            right = src.samples_r[frame];
        }
        if (!fading_) {
            return;
        }
        const std::uint64_t at = clock_ + offset;
        if (at >= fade_start_ + fade_) {
            return;
        }
        float old_l = src.samples_l[frame];
        float old_r = src.samples_r[frame];
        const bool old_processed =
            previous_ != nullptr && previous_->read(src, frame, cursor_previous, old_l, old_r);
        if (!processed && !old_processed) {
            return; // both play the source: keep it bit for bit
        }
        const float w = static_cast<float>(at - fade_start_ + 1) / static_cast<float>(fade_ + 1);
        left = old_l + w * (left - old_l);
        right = old_r + w * (right - old_r);
    }

    /// RT: the version being played (null: the source). For tests and diagnostics on the thread that
    /// calls `begin_block_rt`.
    [[nodiscard]] const TuneVersion* current_rt() const noexcept { return current_; }
    [[nodiscard]] bool fading_rt() const noexcept { return fading_; }

private:
    std::shared_ptr<const core::AudioClipBuffer> source_;
    std::atomic<const TuneVersion*> pending_{nullptr};
    // Owned by the audio thread:
    const TuneVersion* current_ = nullptr;
    const TuneVersion* previous_ = nullptr;
    std::uint64_t clock_ = 0;
    std::uint64_t fade_start_ = 0;
    std::uint32_t fade_ = 1;
    bool fading_ = false;
    bool started_ = false;
};

} // namespace baccan::audio
