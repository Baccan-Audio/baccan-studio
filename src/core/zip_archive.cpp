#include "core/zip_archive.hpp"

#include "core/sha256.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <fcntl.h>
#include <unistd.h>

namespace baccan::core {

namespace {

constexpr std::uint32_t kLocalSig = 0x04034b50U;
constexpr std::uint32_t kCentralSig = 0x02014b50U;
constexpr std::uint32_t kEocdSig = 0x06054b50U;
constexpr std::uint32_t kEocd64Sig = 0x06064b50U;
constexpr std::uint32_t kLocator64Sig = 0x07064b50U;
constexpr std::uint32_t kDescriptorSig = 0x08074b50U;
constexpr std::uint16_t kFlagDescriptor = 0x0008U;
constexpr std::uint16_t kFlagUtf8 = 0x0800U;
constexpr std::uint16_t kVersion64 = 45;
constexpr std::size_t kChunk = 1U << 20; // 1 MiB copy buffer

void put16(std::string& s, std::uint16_t v) {
    s.push_back(static_cast<char>(v & 0xFFU));
    s.push_back(static_cast<char>((v >> 8) & 0xFFU));
}
void put32(std::string& s, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFU));
    }
}
void put64(std::string& s, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFU));
    }
}
std::uint16_t get16(const unsigned char* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
std::uint32_t get32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t get64(const unsigned char* p) {
    return static_cast<std::uint64_t>(get32(p)) | (static_cast<std::uint64_t>(get32(p + 4)) << 32);
}

constexpr std::uint16_t kDosTime = 0;                          // 00:00:00
constexpr std::uint16_t kDosDate = (1 << 5) | 1 | ((2026 - 1980) << 9); // fixed date: reproducible

} // namespace

// ---- ZipWriter --------------------------------------------------------------------------------

ZipWriter::~ZipWriter() {
    if (open_) {
        abort();
    }
}

bool ZipWriter::fail(std::string message) {
    if (error_.empty()) {
        error_ = std::move(message);
    }
    return false;
}

bool ZipWriter::open(const std::filesystem::path& path) {
    final_path_ = path;
    temp_path_ = path;
    temp_path_ += ".tmp";
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    out_.open(temp_path_, std::ios::binary | std::ios::trunc);
    if (!out_) {
        return fail("Cannot open for writing: " + temp_path_.string());
    }
    open_ = true;
    pos_ = 0;
    entries_.clear();
    error_.clear();
    return true;
}

bool ZipWriter::write(const void* data, std::size_t size) {
    out_.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!out_) {
        return fail("Write error (disk full?): " + temp_path_.string());
    }
    pos_ += size;
    return true;
}

bool ZipWriter::begin_entry(std::string_view name, std::uint16_t method, Entry& entry) {
    entry.name = std::string(name);
    entry.method = method;
    entry.offset = pos_;
    std::string h;
    put32(h, kLocalSig);
    put16(h, kVersion64);
    put16(h, kFlagDescriptor | kFlagUtf8);
    put16(h, method);
    put16(h, kDosTime);
    put16(h, kDosDate);
    put32(h, 0);          // crc: in the data descriptor
    put32(h, 0xFFFFFFFFU); // sizes: zip64, in the data descriptor
    put32(h, 0xFFFFFFFFU);
    put16(h, static_cast<std::uint16_t>(name.size()));
    put16(h, 20); // extra length
    h.append(name);
    put16(h, 0x0001); // zip64 extra
    put16(h, 16);
    put64(h, 0);
    put64(h, 0);
    return write(h.data(), h.size());
}

bool ZipWriter::end_entry(Entry& entry) {
    std::string d;
    put32(d, kDescriptorSig);
    put32(d, entry.crc);
    put64(d, entry.comp_size);
    put64(d, entry.size);
    if (!write(d.data(), d.size())) {
        return false;
    }
    entries_.push_back(entry);
    return true;
}

bool ZipWriter::add_data(std::string_view name, std::string_view data, bool deflate_it) {
    if (!open_) {
        return fail("archive not open");
    }
    Entry e;
    if (!begin_entry(name, deflate_it ? 8 : 0, e)) {
        return false;
    }
    e.size = data.size();
    e.crc = static_cast<std::uint32_t>(
        crc32(0L, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
    if (!deflate_it) {
        e.comp_size = data.size();
        if (!write(data.data(), data.size())) {
            return false;
        }
        return end_entry(e);
    }
    z_stream zs{};
    if (deflateInit2(&zs, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return fail("deflateInit failed");
    }
    std::array<unsigned char, 1U << 16> buf{};
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data())); // NOLINT
    zs.avail_in = static_cast<uInt>(data.size());
    int rc = Z_OK;
    std::uint64_t written = 0;
    do {
        zs.next_out = buf.data();
        zs.avail_out = static_cast<uInt>(buf.size());
        rc = deflate(&zs, Z_FINISH);
        const std::size_t produced = buf.size() - zs.avail_out;
        if (produced > 0 && !write(buf.data(), produced)) {
            deflateEnd(&zs);
            return false;
        }
        written += produced;
    } while (rc == Z_OK);
    deflateEnd(&zs);
    if (rc != Z_STREAM_END) {
        return fail("deflate failed");
    }
    e.comp_size = written;
    return end_entry(e);
}

bool ZipWriter::add_file(std::string_view name, const std::filesystem::path& source) {
    if (!open_) {
        return fail("archive not open");
    }
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        return fail("Cannot read " + source.string());
    }
    Entry e;
    if (!begin_entry(name, 0, e)) {
        return false;
    }
    std::vector<char> buf(kChunk);
    std::uint32_t crc = static_cast<std::uint32_t>(crc32(0L, nullptr, 0));
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        crc = static_cast<std::uint32_t>(crc32(crc, reinterpret_cast<const Bytef*>(buf.data()),
                                               static_cast<uInt>(got)));
        if (!write(buf.data(), static_cast<std::size_t>(got))) {
            return false;
        }
        e.size += static_cast<std::uint64_t>(got);
    }
    e.comp_size = e.size;
    e.crc = crc;
    return end_entry(e);
}

bool ZipWriter::close() {
    if (!open_) {
        return false;
    }
    const std::uint64_t cd_offset = pos_;
    for (const Entry& e : entries_) {
        std::string c;
        put32(c, kCentralSig);
        put16(c, static_cast<std::uint16_t>(kVersion64 | (3U << 8))); // made by: Unix
        put16(c, kVersion64);
        put16(c, kFlagDescriptor | kFlagUtf8);
        put16(c, e.method);
        put16(c, kDosTime);
        put16(c, kDosDate);
        put32(c, e.crc);
        put32(c, 0xFFFFFFFFU);
        put32(c, 0xFFFFFFFFU);
        put16(c, static_cast<std::uint16_t>(e.name.size()));
        put16(c, 28); // zip64 extra: header 4 + 3 x 8
        put16(c, 0);  // comment
        put16(c, 0);  // disk
        put16(c, 0);  // internal attrs
        put32(c, 0x81A40000U); // external attrs: regular file 0644
        put32(c, 0xFFFFFFFFU);
        c.append(e.name);
        put16(c, 0x0001);
        put16(c, 24);
        put64(c, e.size);
        put64(c, e.comp_size);
        put64(c, e.offset);
        if (!write(c.data(), c.size())) {
            return false;
        }
    }
    const std::uint64_t cd_size = pos_ - cd_offset;
    const std::uint64_t eocd64_offset = pos_;
    std::string t;
    put32(t, kEocd64Sig);
    put64(t, 44);
    put16(t, static_cast<std::uint16_t>(kVersion64 | (3U << 8)));
    put16(t, kVersion64);
    put32(t, 0);
    put32(t, 0);
    put64(t, entries_.size());
    put64(t, entries_.size());
    put64(t, cd_size);
    put64(t, cd_offset);
    put32(t, kLocator64Sig);
    put32(t, 0);
    put64(t, eocd64_offset);
    put32(t, 1);
    put32(t, kEocdSig);
    put16(t, 0);
    put16(t, 0);
    put16(t, 0xFFFFU);
    put16(t, 0xFFFFU);
    put32(t, 0xFFFFFFFFU);
    put32(t, 0xFFFFFFFFU);
    put16(t, 0);
    if (!write(t.data(), t.size())) {
        return false;
    }
    out_.flush();
    const bool wrote_ok = static_cast<bool>(out_);
    out_.close();
    open_ = false;
    if (!wrote_ok) {
        std::error_code rm;
        std::filesystem::remove(temp_path_, rm);
        return fail("Write error (disk full?): " + temp_path_.string());
    }
    std::error_code ec;
    std::filesystem::rename(temp_path_, final_path_, ec);
    if (ec) {
        std::filesystem::remove(temp_path_, ec);
        return fail("Cannot move the archive into place: " + final_path_.string());
    }
    return true;
}

void ZipWriter::abort() {
    if (out_.is_open()) {
        out_.close();
    }
    std::error_code ec;
    std::filesystem::remove(temp_path_, ec);
    open_ = false;
}

// ---- ZipReader --------------------------------------------------------------------------------

bool ZipReader::fail(std::string message) {
    if (error_.empty()) {
        error_ = std::move(message);
    }
    return false;
}

bool is_zip_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char sig[4] = {};
    in.read(reinterpret_cast<char*>(sig), 4);
    return in.gcount() == 4 && get32(sig) == kLocalSig;
}

bool ZipReader::open(const std::filesystem::path& path) {
    entries_.clear();
    error_.clear();
    file_size_ = 0;
    if (in_.is_open()) {
        in_.close();
    }
    in_.clear();
    in_.open(path, std::ios::binary | std::ios::ate);
    auto& in = in_;
    const auto end = in.tellg();
    if (!in || end < 0) {
        return fail("Cannot open " + path.string());
    }
    const auto file_size = static_cast<std::uint64_t>(end);
    file_size_ = file_size;
    const std::uint64_t tail = std::min<std::uint64_t>(file_size, 22U + 65535U + 20U);
    std::vector<unsigned char> buf(static_cast<std::size_t>(tail));
    in.seekg(static_cast<std::streamoff>(file_size - tail));
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(tail));
    // Find the end-of-central-directory record, scanning backwards.
    std::int64_t eocd = -1;
    for (std::int64_t i = static_cast<std::int64_t>(tail) - 22; i >= 0; --i) {
        if (get32(buf.data() + i) == kEocdSig) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        return fail("Not a ZIP archive (no end-of-central-directory record)");
    }
    const unsigned char* e = buf.data() + eocd;
    std::uint64_t count = get16(e + 10);
    std::uint64_t cd_size = get32(e + 12);
    std::uint64_t cd_offset = get32(e + 16);
    if (count == 0xFFFFU || cd_size == 0xFFFFFFFFU || cd_offset == 0xFFFFFFFFU) {
        // zip64: the locator sits right before the EOCD, pointing at the zip64 record.
        if (eocd < 20 || get32(buf.data() + eocd - 20) != kLocator64Sig) {
            return fail("Corrupt zip64 archive (no locator)");
        }
        const std::uint64_t rec_off = get64(buf.data() + eocd - 20 + 8);
        unsigned char rec[56] = {};
        in.clear();
        in.seekg(static_cast<std::streamoff>(rec_off));
        in.read(reinterpret_cast<char*>(rec), sizeof rec);
        if (in.gcount() != static_cast<std::streamsize>(sizeof rec) || get32(rec) != kEocd64Sig) {
            return fail("Corrupt zip64 end-of-central-directory record");
        }
        count = get64(rec + 32);
        cd_size = get64(rec + 40);
        cd_offset = get64(rec + 48);
    }
    if (cd_offset > file_size || cd_size > file_size - cd_offset || cd_size > (1ULL << 28)) {
        return fail("Corrupt central directory");
    }
    std::vector<unsigned char> cd(static_cast<std::size_t>(cd_size));
    in.clear();
    in.seekg(static_cast<std::streamoff>(cd_offset));
    in.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cd_size));
    if (in.gcount() != static_cast<std::streamsize>(cd_size)) {
        return fail("Truncated central directory");
    }
    std::size_t p = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        if (p + 46 > cd.size() || get32(cd.data() + p) != kCentralSig) {
            return fail("Corrupt central directory entry");
        }
        const unsigned char* h = cd.data() + p;
        Entry en;
        en.method = get16(h + 10);
        en.crc = get32(h + 16);
        en.comp_size = get32(h + 20);
        en.size = get32(h + 24);
        const std::size_t name_len = get16(h + 28);
        const std::size_t extra_len = get16(h + 30);
        const std::size_t comment_len = get16(h + 32);
        en.offset = get32(h + 42);
        if (p + 46 + name_len + extra_len + comment_len > cd.size()) {
            return fail("Corrupt central directory entry");
        }
        en.name.assign(reinterpret_cast<const char*>(h + 46), name_len);
        const unsigned char* x = h + 46 + name_len;
        for (std::size_t xo = 0; xo + 4 <= extra_len;) {
            const std::uint16_t id = get16(x + xo);
            const std::size_t len = get16(x + xo + 2);
            if (id == 0x0001 && xo + 4 + len <= extra_len) {
                std::size_t q = xo + 4;
                if (en.size == 0xFFFFFFFFU && q + 8 <= xo + 4 + len) {
                    en.size = get64(x + q);
                    q += 8;
                }
                if (en.comp_size == 0xFFFFFFFFU && q + 8 <= xo + 4 + len) {
                    en.comp_size = get64(x + q);
                    q += 8;
                }
                if (en.offset == 0xFFFFFFFFU && q + 8 <= xo + 4 + len) {
                    en.offset = get64(x + q);
                }
            }
            xo += 4 + len;
        }
        entries_.push_back(std::move(en));
        p += 46 + name_len + extra_len + comment_len;
    }
    return true;
}

const ZipReader::Entry* ZipReader::find(std::string_view name) const {
    const auto it = std::ranges::find_if(entries_, [&](const Entry& e) { return e.name == name; });
    return it == entries_.end() ? nullptr : &*it;
}

bool ZipReader::seek_data(const Entry& entry) {
    unsigned char lh[30] = {};
    if (entry.offset > file_size_ || file_size_ - entry.offset < sizeof lh) {
        return fail("Corrupt local header for " + entry.name);
    }
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(entry.offset));
    in_.read(reinterpret_cast<char*>(lh), sizeof lh);
    if (in_.gcount() != static_cast<std::streamsize>(sizeof lh) || get32(lh) != kLocalSig) {
        return fail("Corrupt local header for " + entry.name);
    }
    const std::uint64_t header_size = sizeof lh + get16(lh + 26) + get16(lh + 28);
    const std::uint64_t available = file_size_ - entry.offset;
    if (header_size > available || entry.comp_size > available - header_size) {
        return fail("Truncated entry " + entry.name);
    }
    in_.seekg(static_cast<std::streamoff>(entry.offset + header_size));
    return in_.good() || fail("Cannot seek to " + entry.name);
}

std::string ZipReader::asset_key(const Entry& entry) {
    if (!seek_data(entry)) {
        return {};
    }
    const std::string payload = sha256_stream_hex(in_, entry.comp_size);
    if (payload.empty()) {
        fail("Cannot read " + entry.name);
        return {};
    }
    // Include the decoding fields so no alternate interpretation of the same bytes can hit a
    // cache entry produced under a different layout or checksum.
    return sha256_hex(payload + ':' + std::to_string(entry.method) + ':' + std::to_string(entry.size) +
                      ':' + std::to_string(entry.crc));
}

bool ZipReader::stream(const Entry& entry,
                       const std::function<bool(const char*, std::size_t)>& sink) {
    if (!seek_data(entry)) {
        return false;
    }
    auto& in = in_;

    std::uint32_t crc = static_cast<std::uint32_t>(crc32(0L, nullptr, 0));
    std::uint64_t produced = 0;
    std::vector<char> in_buf(kChunk);
    std::uint64_t remaining = entry.comp_size;

    bool too_big = false; // stops a "zip bomb" before it fills memory or the disk
    const auto emit = [&](const char* data, std::size_t size) {
        if (size > entry.size - produced) {
            too_big = true;
            return false;
        }
        crc = static_cast<std::uint32_t>(crc32(crc, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(size)));
        produced += size;
        return sink(data, size);
    };

    if (entry.method == 0) {
        while (remaining > 0) {
            const auto want = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, in_buf.size()));
            in.read(in_buf.data(), want);
            if (in.gcount() != want) {
                return fail("Truncated entry " + entry.name);
            }
            if (!emit(in_buf.data(), static_cast<std::size_t>(want))) {
                return fail((too_big ? "Larger than declared: " : "Cannot write ") + entry.name);
            }
            remaining -= static_cast<std::uint64_t>(want);
        }
    } else if (entry.method == 8) {
        z_stream zs{};
        if (inflateInit2(&zs, -15) != Z_OK) {
            return fail("inflateInit failed");
        }
        std::vector<char> out_buf(kChunk);
        int rc = Z_OK;
        while (rc != Z_STREAM_END) {
            if (zs.avail_in == 0) {
                const auto want = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, in_buf.size()));
                if (want == 0) {
                    inflateEnd(&zs);
                    return fail("Truncated deflate stream in " + entry.name);
                }
                in.read(in_buf.data(), want);
                if (in.gcount() != want) {
                    inflateEnd(&zs);
                    return fail("Truncated entry " + entry.name);
                }
                remaining -= static_cast<std::uint64_t>(want);
                zs.next_in = reinterpret_cast<Bytef*>(in_buf.data());
                zs.avail_in = static_cast<uInt>(want);
            }
            zs.next_out = reinterpret_cast<Bytef*>(out_buf.data());
            zs.avail_out = static_cast<uInt>(out_buf.size());
            rc = inflate(&zs, Z_NO_FLUSH);
            if (rc != Z_OK && rc != Z_STREAM_END) {
                inflateEnd(&zs);
                return fail("Corrupt deflate data in " + entry.name);
            }
            const std::size_t got = out_buf.size() - zs.avail_out;
            if (got > 0 && !emit(out_buf.data(), got)) {
                inflateEnd(&zs);
                return fail((too_big ? "Larger than declared: " : "Cannot write ") + entry.name);
            }
        }
        inflateEnd(&zs);
    } else {
        return fail("Unsupported compression method in " + entry.name);
    }
    if (produced != entry.size || crc != entry.crc) {
        return fail("Checksum mismatch in " + entry.name + " (corrupt archive)");
    }
    return true;
}

bool ZipReader::read(const Entry& entry, std::string& out, std::uint64_t max_size) {
    if (entry.size > max_size) {
        return fail(entry.name + " is too large");
    }
    out.clear();
    out.reserve(static_cast<std::size_t>(entry.size));
    return stream(entry, [&out](const char* d, std::size_t n) {
        out.append(d, n);
        return true;
    });
}

bool ZipReader::extract(const Entry& entry, const std::filesystem::path& dest) {
    if (dest.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(dest.parent_path(), ec);
    }
    {
        std::error_code ec;
        const auto folder = dest.has_parent_path() ? dest.parent_path() : std::filesystem::path(".");
        const auto space = std::filesystem::space(folder, ec);
        if (!ec && entry.size > space.available) {
            return fail("Not enough disk space to extract " + entry.name);
        }
    }
    struct TempFile {
        std::string name;
        ~TempFile() { if (!name.empty()) { (void)::unlink(name.c_str()); } }
    };
    std::string pattern = (dest.parent_path() / ".baccan-extract.XXXXXX").string();
    const int fd = ::mkostemp(pattern.data(), O_CLOEXEC);
    if (fd < 0) {
        return fail("Cannot create temporary file for " + dest.string());
    }
    TempFile tmp{std::move(pattern)};
    const auto close_file = [](std::FILE* file) noexcept { (void)std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> out(::fdopen(fd, "wb"), close_file);
    if (!out) {
        (void)::close(fd);
        return fail("Cannot open temporary file for " + dest.string());
    }
    const bool ok = stream(entry, [&out](const char* d, std::size_t n) {
        return std::fwrite(d, 1, n, out.get()) == n;
    });
    if (std::fclose(out.release()) != 0) {
        return fail("Cannot finish writing " + dest.string());
    }
    if (!ok) {
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp.name, dest, ec);
    if (ec) {
        return fail("Cannot move " + dest.string() + " into place");
    }
    tmp.name.clear();
    return true;
}

} // namespace baccan::core
