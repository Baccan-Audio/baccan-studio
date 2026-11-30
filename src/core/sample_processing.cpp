#include "core/sample_processing.hpp"

#include "core/sfz_import.hpp"
#include "core/wav_io.hpp"
#include "core/audio_codecs.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <cmath>
#include <system_error>

namespace baccan::core {
namespace {

/// A copy with both channels cut to the common frame count.
AudioClipBuffer copy_of(const AudioClipBuffer& in) {
    AudioClipBuffer out;
    out.sample_rate = in.sample_rate;
    const auto n = static_cast<std::ptrdiff_t>(in.frame_count());
    out.samples_l.assign(in.samples_l.begin(), in.samples_l.begin() + n);
    out.samples_r.assign(in.samples_r.begin(), in.samples_r.begin() + n);
    return out;
}

std::size_t frames_for_ms(const AudioClipBuffer& buffer, double ms) {
    const double frames = std::max(0.0, ms) * 0.001 * static_cast<double>(buffer.sample_rate);
    return static_cast<std::size_t>(std::llround(frames));
}

void clean_credit_text(std::string& text, std::size_t limit) {
    std::string out = text_to_utf8(text);
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20U || c == 0x7F) {
            c = ' '; // one line: newlines and tabs become spaces
        }
    }
    const auto first = out.find_first_not_of(' ');
    out = first == std::string::npos ? std::string{} : out.substr(first, out.find_last_not_of(' ') - first + 1);
    truncate_utf8(out, limit);
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    text = std::move(out);
}

} // namespace

void sanitize_credit(SampleCredit& credit) {
    clean_credit_text(credit.author, kMaxCreditText);
    clean_credit_text(credit.source, kMaxCreditSource);
    clean_credit_text(credit.licence, kMaxCreditText);
}

AudioClipBuffer remove_dc_offset(const AudioClipBuffer& in) {
    AudioClipBuffer out = copy_of(in);
    for (std::vector<float>* channel : {&out.samples_l, &out.samples_r}) {
        if (channel->empty()) {
            continue;
        }
        double sum = 0.0;
        for (const float v : *channel) {
            sum += static_cast<double>(v);
        }
        const auto mean = static_cast<float>(sum / static_cast<double>(channel->size()));
        for (float& v : *channel) {
            v -= mean;
        }
    }
    return out;
}

AudioClipBuffer trim_silence(const AudioClipBuffer& in, float threshold_db) {
    const std::size_t n = in.frame_count();
    const float threshold = std::pow(10.0F, threshold_db / 20.0F);
    const auto loud = [&](std::size_t i) {
        return std::fabs(in.samples_l[i]) > threshold || std::fabs(in.samples_r[i]) > threshold;
    };
    std::size_t first = 0;
    while (first < n && !loud(first)) {
        ++first;
    }
    if (first == n) {
        return copy_of(in); // all silence: nothing sensible to cut
    }
    std::size_t last = n;
    while (last > first + 1 && !loud(last - 1)) {
        --last;
    }
    AudioClipBuffer out;
    out.sample_rate = in.sample_rate;
    const auto a = static_cast<std::ptrdiff_t>(first);
    const auto b = static_cast<std::ptrdiff_t>(last);
    out.samples_l.assign(in.samples_l.begin() + a, in.samples_l.begin() + b);
    out.samples_r.assign(in.samples_r.begin() + a, in.samples_r.begin() + b);
    return out;
}

AudioClipBuffer normalize_peak(const AudioClipBuffer& in, float peak_db) {
    AudioClipBuffer out = copy_of(in);
    float peak = 0.0F;
    for (std::size_t i = 0; i < out.frame_count(); ++i) {
        peak = std::max({peak, std::fabs(out.samples_l[i]), std::fabs(out.samples_r[i])});
    }
    if (!(peak > 1.0e-6F)) {
        return out;
    }
    const float gain = std::pow(10.0F, peak_db / 20.0F) / peak;
    for (std::size_t i = 0; i < out.frame_count(); ++i) {
        out.samples_l[i] *= gain;
        out.samples_r[i] *= gain;
    }
    return out;
}

AudioClipBuffer apply_fades(const AudioClipBuffer& in, double fade_in_ms, double fade_out_ms) {
    AudioClipBuffer out = copy_of(in);
    const std::size_t n = out.frame_count();
    const std::size_t fade_in = std::min(frames_for_ms(out, fade_in_ms), n / 2);
    const std::size_t fade_out = std::min(frames_for_ms(out, fade_out_ms), n / 2);
    for (std::size_t i = 0; i < fade_in; ++i) {
        const float g = static_cast<float>(i) / static_cast<float>(fade_in);
        out.samples_l[i] *= g;
        out.samples_r[i] *= g;
    }
    for (std::size_t i = 0; i < fade_out; ++i) {
        const float g = static_cast<float>(i) / static_cast<float>(fade_out);
        out.samples_l[n - 1 - i] *= g;
        out.samples_r[n - 1 - i] *= g;
    }
    return out;
}

std::shared_ptr<const AudioClipBuffer>
process_sample(const std::shared_ptr<const AudioClipBuffer>& source,
               const SampleProcessing& processing) {
    if (source == nullptr || !processing.any()) {
        return source;
    }
    AudioClipBuffer out = copy_of(*source);
    if (processing.remove_dc) {
        out = remove_dc_offset(out);
    }
    if (processing.trim_silence) {
        out = trim_silence(out);
    }
    if (processing.normalize) {
        out = normalize_peak(out);
    }
    if (processing.fade) {
        out = apply_fades(out);
    }
    return std::make_shared<const AudioClipBuffer>(std::move(out));
}

bool load_sample_slot_audio(SampleSlotModel& slot, const std::filesystem::path& base_dir) {
    slot.source.reset();
    slot.buffer.reset();
    if (slot.audio_path.empty()) {
        return false;
    }
    std::filesystem::path file(slot.audio_path);
    if (file.is_relative() && !base_dir.empty()) {
        file = base_dir / file;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return false;
    }
    std::shared_ptr<AudioClipBuffer> decoded = load_audio_file(file);
    if (decoded == nullptr || decoded->frame_count() == 0) {
        return false;
    }
    // A float file may hold NaN or infinity, which would stay in a device's filters for good.
    for (std::vector<float>* channel : {&decoded->samples_l, &decoded->samples_r}) {
        for (float& v : *channel) {
            if (!std::isfinite(v)) {
                v = 0.0F;
            }
        }
    }
    slot.source = std::move(decoded);
    slot.buffer = process_sample(slot.source, slot.processing);
    return true;
}

SampleSlotModel make_sample_slot(std::uint32_t slot, const std::filesystem::path& file,
                                 const SampleProcessing& processing) {
    std::error_code ec;
    std::filesystem::path full = std::filesystem::weakly_canonical(file, ec);
    if (ec || full.empty()) {
        full = file;
    }
    SampleSlotModel out;
    out.slot = slot;
    out.name = file.filename().string();
    out.audio_path = full.string();
    out.processing = processing;
    out.credit = library_credit(full);
    (void)load_sample_slot_audio(out);
    return out;
}

} // namespace baccan::core
