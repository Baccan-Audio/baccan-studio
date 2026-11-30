#include "core/flp_reader.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

namespace baccan::core::flp {

namespace {

// ---- Event ids (see docs/FLP_IMPORT.md) ---------------------------------------------------------
constexpr std::uint8_t kChanEnabled = 0;
constexpr std::uint8_t kTimeSigNum = 17;
constexpr std::uint8_t kTimeSigDen = 18;
constexpr std::uint8_t kChanType = 21;
constexpr std::uint8_t kChanRoutedByte = 22; // FL <= 24: target mixer insert (i8)
constexpr std::uint8_t kChanNew = 64;
constexpr std::uint8_t kPatNew = 65;
constexpr std::uint8_t kTempoCoarse = 66;
constexpr std::uint8_t kTempoFine = 93;
constexpr std::uint8_t kSlotIndex = 98;
constexpr std::uint8_t kArrangementNew = 99;
constexpr std::uint8_t kChanRoutedWord = 104; // FL >= 25: target mixer insert (u16)
constexpr std::uint8_t kChanColor = 128;
constexpr std::uint8_t kChanRootNote = 135;
constexpr std::uint8_t kChanParameters = 215;
constexpr std::uint8_t kTimeMarkerPosition = 148;
constexpr std::uint8_t kTimeMarkerName = 205;
constexpr std::uint8_t kInsertOutput = 147; // last event of every mixer insert
constexpr std::uint8_t kTempo = 156;        // BPM * 1000
constexpr std::uint8_t kFl26Quirk = 172;    // FL 26 writes a 3-byte payload for this id
constexpr std::uint8_t kChanNameOld = 192;
constexpr std::uint8_t kPatName = 193;
constexpr std::uint8_t kTitle = 194;
constexpr std::uint8_t kSamplePath = 196;
constexpr std::uint8_t kVersion = 199;
constexpr std::uint8_t kPluginInternalName = 201;
constexpr std::uint8_t kPluginName = 203;
constexpr std::uint8_t kInsertName = 204;
constexpr std::uint8_t kChanLevels = 219;
constexpr std::uint8_t kPatNotes = 224;
constexpr std::uint8_t kRemoteController = 227;
constexpr std::uint8_t kAutomationData = 234;
constexpr std::uint8_t kMixerParams = 225;
constexpr std::uint8_t kPlaylist = 233;
constexpr std::uint8_t kInsertFlags = 236;
constexpr std::uint8_t kTrackData = 238;
constexpr std::uint8_t kTrackName = 239;

constexpr std::uint16_t kPatternBase = 20480;

enum class Context : std::uint8_t { Project, Channel, Pattern, Mixer, Arrangement };

std::uint16_t rd_u16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8U));
}
std::uint32_t rd_u32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80U) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800U) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp < 0x10000U) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

/// FL 11.5+ stores text as UTF-16LE; older versions use 8-bit strings.
std::string decode_text(std::span<const std::uint8_t> data, bool utf16) {
    std::string out;
    if (utf16) {
        for (std::size_t i = 0; i + 1 < data.size(); i += 2) {
            std::uint32_t cu = rd_u16(&data[i]);
            if (cu == 0U) {
                break;
            }
            if (cu >= 0xD800U && cu <= 0xDBFFU && i + 3 < data.size()) {
                const std::uint32_t lo = rd_u16(&data[i + 2]);
                if (lo >= 0xDC00U && lo <= 0xDFFFU) {
                    cu = 0x10000U + ((cu - 0xD800U) << 10U) + (lo - 0xDC00U);
                    i += 2;
                }
            }
            if (cu >= 0xD800U && cu <= 0xDFFFU) {
                cu = 0xFFFDU; // a surrogate without its pair
            }
            append_utf8(out, cu);
        }
    } else {
        for (const std::uint8_t c : data) {
            if (c == 0U) {
                break;
            }
            append_utf8(out, c); // Latin-1 → UTF-8
        }
    }
    return out;
}

/// Playlist offsets are stored either as int32 ticks (pattern items, FL 20+) or float32
/// (audio items in ms / older versions). -1 (or NaN / negative) means "no offset".
double decode_offset(std::uint32_t bits) noexcept {
    if (bits == 0xFFFFFFFFU) {
        return -1.0;
    }
    const float f = std::bit_cast<float>(bits);
    if (std::isfinite(f) && f >= 0.0F && (f == 0.0F || f >= 1.0e-3F)) {
        return static_cast<double>(f);
    }
    if (bits < 100000000U) { // denormal float → plain integer ticks
        return static_cast<double>(bits);
    }
    return -1.0;
}

std::size_t detect_playlist_stride(std::span<const std::uint8_t> data) noexcept {
    for (const std::size_t stride : {std::size_t{88}, std::size_t{80}, std::size_t{60},
                                     std::size_t{32}}) {
        if (data.empty() || data.size() % stride != 0U) {
            continue;
        }
        bool ok = true;
        for (std::size_t off = 0; off + stride <= data.size(); off += stride) {
            if (rd_u16(&data[off + 4]) != kPatternBase) {
                ok = false;
                break;
            }
        }
        if (ok) {
            return stride;
        }
    }
    return 0;
}

class Parser {
public:
    explicit Parser(Project& out) : p_(out) {}

    void on_event(std::uint8_t id, std::uint32_t value, std::span<const std::uint8_t> data) {
        ++p_.event_count;
        switch (id) {
        case kVersion: {
            p_.fl_version = decode_text(data, false);
            p_.fl_major = std::atoi(p_.fl_version.c_str());
            utf16_ = p_.fl_major >= 11;
            return;
        }
        case kTempo:
            if (value >= 10000U && value <= 999000U) {
                p_.tempo = static_cast<double>(value) / 1000.0;
                have_tempo_ = true;
            }
            return;
        case kTempoCoarse:
            if (!have_tempo_ && value >= 10U && value <= 999U) {
                p_.tempo = static_cast<double>(value);
            }
            return;
        case kTempoFine:
            if (!have_tempo_) {
                p_.tempo += static_cast<double>(value) / 1000.0;
            }
            return;
        case kTimeSigNum:
            if (ctx_ == Context::Project && value >= 1U && value <= 32U) {
                p_.time_sig_num = static_cast<int>(value);
            }
            return;
        case kTimeSigDen:
            if (ctx_ == Context::Project && value >= 1U && value <= 32U) {
                p_.time_sig_den = static_cast<int>(value);
            }
            return;
        case kTitle:
            p_.title = decode_text(data, utf16_);
            return;
        case kChanNew:
            ctx_ = Context::Channel;
            channel_ = channel_index(static_cast<int>(value));
            return;
        case kPatNew:
            ctx_ = Context::Pattern;
            pattern_ = pattern_index(static_cast<int>(value));
            return;
        case kArrangementNew:
            ctx_ = Context::Arrangement;
            ++arrangements_;
            return;
        case kTrackData:
            if (arrangements_ <= 1 && data.size() >= 13U) {
                PlaylistTrack t;
                t.enabled = data[12] != 0U;
                p_.playlist_tracks.push_back(std::move(t));
            }
            return;
        case kTrackName:
            if (arrangements_ <= 1 && !p_.playlist_tracks.empty()) {
                p_.playlist_tracks.back().name = decode_text(data, utf16_);
            }
            return;
        case kTimeMarkerPosition:
            if (arrangements_ <= 1) {
                TimeMarker m;
                m.position = value & 0x00FFFFFFU;
                m.kind = (value >> 24U) & 0x0FU;
                p_.markers.push_back(std::move(m));
                marker_open_ = true;
            }
            return;
        case kTimeMarkerName:
            if (marker_open_ && !p_.markers.empty()) {
                p_.markers.back().name = decode_text(data, utf16_);
                marker_open_ = false;
            }
            return;
        case kInsertFlags:
            enter_mixer();
            return;
        case kSlotIndex:
            enter_mixer();
            if (!pending_slot_.plugin_internal.empty() || !pending_slot_.name.empty()) {
                pending_slot_.slot = static_cast<int>(value);
                insert(insert_idx_).slots.push_back(std::move(pending_slot_));
            }
            pending_slot_ = {};
            return;
        case kInsertOutput:
            if (ctx_ == Context::Mixer) {
                ++insert_idx_;
            }
            return;
        case kInsertName:
            if (ctx_ == Context::Mixer) {
                insert(insert_idx_).name = decode_text(data, utf16_);
            }
            return;
        case kMixerParams:
            parse_mixer_params(data);
            return;
        case kRemoteController:
            if (data.size() >= 12U) {
                RemoteController rc;
                rc.source_channel = rd_u16(&data[2]);
                rc.parameter = rd_u16(&data[8]);
                rc.destination = rd_u16(&data[10]);
                p_.remotes.push_back(rc);
            }
            return;
        case kPlaylist:
            if (p_.playlist.empty()) {
                parse_playlist(data);
            }
            return;
        case kPatName:
            if (pattern_ != npos) {
                p_.patterns[pattern_].name = decode_text(data, utf16_);
            }
            return;
        case kPatNotes:
            if (pattern_ != npos) {
                parse_notes(data, p_.patterns[pattern_]);
            }
            return;
        case kPluginInternalName:
        case kPluginName:
            if (ctx_ == Context::Mixer) {
                (id == kPluginName ? pending_slot_.name : pending_slot_.plugin_internal) =
                    decode_text(data, utf16_);
            } else if (channel_ != npos && ctx_ == Context::Channel) {
                (id == kPluginName ? chan().name : chan().plugin_internal) =
                    decode_text(data, utf16_);
            }
            return;
        default:
            break;
        }

        if (channel_ == npos || ctx_ != Context::Channel) {
            return;
        }
        switch (id) {
        case kChanType:
            chan().type = static_cast<ChannelType>(value);
            break;
        case kChanEnabled:
            chan().enabled = value != 0U;
            break;
        case kChanRoutedByte:
            chan().mixer_insert = static_cast<std::int8_t>(value);
            break;
        case kChanRoutedWord:
            chan().mixer_insert = static_cast<int>(value);
            break;
        case kChanColor:
            chan().color_bgr = value & 0xFFFFFFU;
            chan().has_color = true;
            break;
        case kChanNameOld:
            if (chan().name.empty()) {
                chan().name = decode_text(data, utf16_);
            }
            break;
        case kSamplePath:
            chan().sample_path = decode_text(data, utf16_);
            break;
        case kAutomationData:
            parse_automation(data, chan());
            break;
        case kChanRootNote:
            if (value <= 127U) {
                chan().root_note = static_cast<int>(value);
            }
            break;
        case kChanParameters:
            if (data.size() >= 112U) {
                chan().stretch_mode = static_cast<std::int32_t>(rd_u32(&data[108]));
            }
            break;
        case kChanLevels:
            if (data.size() >= 8U) {
                chan().pan = static_cast<std::int32_t>(rd_u32(&data[0]));
                chan().volume = rd_u32(&data[4]);
            }
            break;
        default:
            break;
        }
    }

    void finish() {
        std::ranges::sort(p_.inserts, {}, &Insert::index);
    }

private:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    Channel& chan() { return p_.channels[channel_]; }

    std::size_t channel_index(int iid) {
        for (std::size_t i = 0; i < p_.channels.size(); ++i) {
            if (p_.channels[i].iid == iid) {
                return i;
            }
        }
        Channel c;
        c.iid = iid;
        p_.channels.push_back(std::move(c));
        return p_.channels.size() - 1U;
    }

    std::size_t pattern_index(int id) {
        for (std::size_t i = 0; i < p_.patterns.size(); ++i) {
            if (p_.patterns[i].id == id) {
                return i;
            }
        }
        Pattern pat;
        pat.id = id;
        p_.patterns.push_back(std::move(pat));
        return p_.patterns.size() - 1U;
    }

    Insert& insert(int index) {
        for (Insert& ins : p_.inserts) {
            if (ins.index == index) {
                return ins;
            }
        }
        Insert ins;
        ins.index = index;
        p_.inserts.push_back(std::move(ins));
        return p_.inserts.back();
    }

    void enter_mixer() {
        if (ctx_ != Context::Mixer) {
            ctx_ = Context::Mixer;
            insert_idx_ = 0;
        }
    }

    /// Header (17 bytes: u32, i32 LFO amount, u8, u16, u16, u32), u32 point count, then
    /// 24-byte points: f64 delta-beats from the previous point, f64 value, f32 tension, u32.
    static void parse_automation(std::span<const std::uint8_t> data, Channel& ch) {
        if (data.size() < 21U) {
            return;
        }
        const std::uint32_t count = rd_u32(&data[17]);
        double beat = 0.0;
        ch.automation_points.clear();
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t off = 21U + static_cast<std::size_t>(i) * 24U;
            if (off + 16U > data.size()) {
                break;
            }
            double delta = 0.0;
            double value = 0.0;
            std::memcpy(&delta, &data[off], sizeof(double));
            std::memcpy(&value, &data[off + 8U], sizeof(double));
            if (!std::isfinite(delta) || !std::isfinite(value)) {
                break;
            }
            beat += std::max(0.0, delta);
            ch.automation_points.emplace_back(beat, std::clamp(value, 0.0, 1.0));
        }
    }

    static void parse_notes(std::span<const std::uint8_t> data, Pattern& pat) {
        constexpr std::size_t kNoteSize = 24;
        for (std::size_t off = 0; off + kNoteSize <= data.size(); off += kNoteSize) {
            const std::uint8_t* r = &data[off];
            Note n;
            n.position = rd_u32(r + 0);
            n.channel = rd_u16(r + 6);
            n.length = rd_u32(r + 8);
            n.key = static_cast<std::uint8_t>(std::min<std::uint16_t>(rd_u16(r + 12), 127));
            n.pan = r[19];
            n.velocity = r[20];
            pat.notes.push_back(n);
        }
    }

    void parse_playlist(std::span<const std::uint8_t> data) {
        const std::size_t stride = detect_playlist_stride(data);
        if (stride == 0U) {
            return;
        }
        std::uint16_t max_rv = 0;
        for (std::size_t off = 0; off + stride <= data.size(); off += stride) {
            max_rv = std::max(max_rv, rd_u16(&data[off + 12]));
        }
        const int track_base = max_rv <= 198U ? 198 : 499;
        for (std::size_t off = 0; off + stride <= data.size(); off += stride) {
            const std::uint8_t* r = &data[off];
            PlaylistItem it;
            it.position = rd_u32(r + 0);
            const std::uint16_t idx = rd_u16(r + 6);
            it.length = rd_u32(r + 8);
            it.track = std::max(0, track_base - static_cast<int>(rd_u16(r + 12)));
            it.muted = (rd_u16(r + 18) & 0x2000U) != 0U;
            it.is_pattern = idx >= kPatternBase;
            it.ref = it.is_pattern ? idx - kPatternBase : idx;
            it.start_offset = decode_offset(rd_u32(r + 24));
            it.end_offset = decode_offset(rd_u32(r + 28));
            p_.playlist.push_back(it);
        }
    }

    /// 12-byte records: u32 ?, u8 param id, u8 ?, u16 channel_data (bits 0-5 slot,
    /// bits 6-12 insert, FL 26 adds an offset), i32 value.
    void parse_mixer_params(std::span<const std::uint8_t> data) {
        constexpr std::uint8_t kVolume = 0xC0;
        constexpr std::uint8_t kPan = 0xC1;
        struct Rec {
            int raw_insert;
            std::uint8_t id;
            std::int32_t value;
        };
        std::vector<Rec> recs;
        int min_insert = 1 << 30;
        for (std::size_t off = 0; off + 12U <= data.size(); off += 12U) {
            const std::uint8_t id = data[off + 4];
            if (id != kVolume && id != kPan) {
                continue;
            }
            const int raw = (rd_u16(&data[off + 6]) >> 6U) & 0x7F;
            recs.push_back({raw, id, static_cast<std::int32_t>(rd_u32(&data[off + 8]))});
            if (id == kVolume) {
                min_insert = std::min(min_insert, raw);
            }
        }
        for (const Rec& rec : recs) {
            const int index = rec.raw_insert - min_insert;
            if (index < 0 || index > 126) {
                continue;
            }
            Insert& ins = insert(index);
            (rec.id == kVolume ? ins.volume : ins.pan) = rec.value;
        }
    }

    Project& p_;
    Context ctx_ = Context::Project;
    bool utf16_ = true;
    bool have_tempo_ = false;
    std::size_t channel_ = npos;
    std::size_t pattern_ = npos;
    int insert_idx_ = 0;
    int arrangements_ = 0;
    bool marker_open_ = false;
    InsertSlot pending_slot_;
};

} // namespace

const Channel* Project::find_channel(int iid) const noexcept {
    const auto it = std::ranges::find(channels, iid, &Channel::iid);
    return it == channels.end() ? nullptr : &*it;
}

const Pattern* Project::find_pattern(int id) const noexcept {
    const auto it = std::ranges::find(patterns, id, &Pattern::id);
    return it == patterns.end() ? nullptr : &*it;
}

const Insert* Project::find_insert(int index) const noexcept {
    const auto it = std::ranges::find(inserts, index, &Insert::index);
    return it == inserts.end() ? nullptr : &*it;
}

std::optional<Project> parse_flp(std::span<const std::uint8_t> data, std::string* error_out) {
    const auto fail = [error_out](const char* msg) -> std::optional<Project> {
        if (error_out != nullptr) {
            *error_out = msg;
        }
        return std::nullopt;
    };
    if (data.size() < 22U || std::memcmp(data.data(), "FLhd", 4) != 0) {
        return fail("Not an FL Studio project (missing FLhd header)");
    }
    const std::uint32_t hlen = rd_u32(&data[4]);
    if (hlen < 6U || hlen > data.size() - 16U) { // size >= 22: no overflow either way
        return fail("Corrupt FLP header");
    }
    Project proj;
    proj.ppq = rd_u16(&data[12]);
    if (proj.ppq == 0U) {
        proj.ppq = 96;
    }
    std::size_t pos = 8U + hlen;
    if (std::memcmp(&data[pos], "FLdt", 4) != 0) {
        return fail("Corrupt FLP file (missing FLdt chunk)");
    }
    const std::size_t end = std::min<std::size_t>(data.size(), pos + 8U + rd_u32(&data[pos + 4]));
    pos += 8U;

    Parser parser(proj);
    while (pos < end) {
        const std::uint8_t id = data[pos++];
        std::uint32_t value = 0;
        std::span<const std::uint8_t> payload;
        std::size_t size = 0;
        if (id == kFl26Quirk && proj.fl_major >= 26) {
            size = 3;
        } else if (id < 64U) {
            size = 1;
        } else if (id < 128U) {
            size = 2;
        } else if (id < 192U) {
            size = 4;
        } else {
            std::uint32_t len = 0;
            unsigned shift = 0;
            while (true) {
                if (pos >= end || shift > 28U) {
                    return fail("Truncated FLP event");
                }
                const std::uint8_t b = data[pos++];
                len |= static_cast<std::uint32_t>(b & 0x7FU) << shift;
                shift += 7U;
                if ((b & 0x80U) == 0U) {
                    break;
                }
            }
            size = len;
        }
        if (pos + size > end) {
            return fail("Truncated FLP event");
        }
        payload = data.subspan(pos, size);
        if (id < 64U) {
            value = payload[0];
        } else if (id < 128U) {
            value = rd_u16(payload.data());
        } else if (id < 192U && size == 4U) {
            value = rd_u32(payload.data());
        }
        pos += size;
        parser.on_event(id, value, payload);
    }
    parser.finish();
    if (proj.fl_version.empty()) {
        return fail("FLP file has no version information");
    }
    return proj;
}

std::optional<Project> read_flp_file(const std::filesystem::path& path, std::string* error_out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error_out != nullptr) {
            *error_out = "Cannot open " + path.string();
        }
        return std::nullopt;
    }
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in),
                                          std::istreambuf_iterator<char>()};
    return parse_flp(bytes, error_out);
}

} // namespace baccan::core::flp
