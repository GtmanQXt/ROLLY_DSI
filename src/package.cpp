#include "package.hpp"
#include "bit_cast.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_set>
#if REGML_DSI
#include <fcntl.h>
#include <unistd.h>
#endif
namespace regml {
struct Package::FileReader {
    std::ifstream stream;
    std::mutex mutex;
    static constexpr std::size_t kCacheSize = 65536;
    std::vector<std::uint8_t> cache;
    std::size_t cache_offset = 0;
    std::size_t cache_len = 0;
    explicit FileReader(std::ifstream file) : stream(std::move(file)) {}
#if REGML_DSI
    // Plain file-descriptor reads: picolibc's fread may go one fgetc per byte, which made
    // every 64 KB cache refill cost tens of milliseconds on the DSi.
    int fd = -1;
    ~FileReader() {
        if (fd >= 0)
            ::close(fd);
    }
    bool read_at(std::size_t offset, std::uint8_t *dst, std::size_t bytes, std::size_t &got) noexcept {
        got = 0;
        if (fd < 0 || ::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0)
            return false;
        while (got < bytes) {
            const auto n = ::read(fd, dst + got, bytes - got);
            if (n <= 0)
                break;
            got += static_cast<std::size_t>(n);
        }
        return true;
    }
#endif
};
Package Package::load(const std::filesystem::path &path, LoadLimits limits) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream)
        throw Error(ErrorKind::io, "cannot open package: " + path.string());
    const auto end = stream.tellg();
    if (end < 0)
        throw Error(ErrorKind::io, "cannot determine package size");
    const auto length = static_cast<std::uint64_t>(static_cast<std::streamoff>(end));
    if (length > limits.max_file_bytes || length > std::numeric_limits<std::size_t>::max() ||
        length > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))
        throw Error(ErrorKind::unsupported, "package exceeds configured file size limit");
    Package package;
    package.source_path_ = path;
    package.reader_ = std::make_shared<FileReader>(std::move(stream));
#if REGML_DSI
    package.reader_->fd = ::open(path.string().c_str(), O_RDONLY);
#endif
    package.size_ = static_cast<std::size_t>(length);
    package.parse(limits);
    return package;
}
Package Package::from_bytes(std::vector<std::uint8_t> bytes, LoadLimits limits) {
    if (bytes.size() > limits.max_file_bytes)
        throw Error(ErrorKind::unsupported, "package exceeds configured file size limit");
    Package package;
    package.bytes_ = std::move(bytes);
    package.size_ = package.bytes_.size();
    package.parse(limits);
    return package;
}
std::vector<std::uint8_t> Package::read_bytes(std::size_t offset, std::size_t length) const {
    std::vector<std::uint8_t> bytes(length);
    read_into(offset, bytes);
    return bytes;
}
void Package::read_small(std::size_t offset, std::span<std::uint8_t> output) const {
#if REGML_DSI
    if (bytes_.empty() && reader_ && offset <= size_ && output.size() <= size_ - offset) {
        std::scoped_lock lock(reader_->mutex);
        const bool cached = offset >= reader_->cache_offset &&
                            offset + output.size() <= reader_->cache_offset + reader_->cache_len;
        std::size_t got = 0;
        if (!cached && reader_->read_at(offset, output.data(), output.size(), got) && got == output.size())
            return;
    }
#endif
    read_into(offset, output);
}
void Package::read_into(std::size_t offset, std::span<std::uint8_t> output) const {
    const auto length = output.size();
    if (offset > size_ || length > size_ - offset)
        throw Error(ErrorKind::malformed, "package read exceeds file bounds", offset);
    if (!bytes_.empty()) {
        std::copy_n(bytes_.data() + offset, length, output.data());
        return;
    }
    if (source_path_.empty() && size_ == 0)
        return;
    if (source_path_.empty())
        throw Error(ErrorKind::io, "package bytes are unavailable", offset);
    if (!reader_)
        throw Error(ErrorKind::io, "package reader is unavailable", offset);
    std::scoped_lock lock(reader_->mutex);
    auto &stream = reader_->stream;
    if (length == 0)
        return;
    if (length <= FileReader::kCacheSize) {
        if (offset < reader_->cache_offset ||
            offset + length > reader_->cache_offset + reader_->cache_len) {
            if (reader_->cache.empty())
                reader_->cache.resize(FileReader::kCacheSize);
            const auto to_read = std::min(FileReader::kCacheSize, size_ - offset);
#if REGML_DSI
            std::size_t fd_got = 0;
            reader_->cache_len = 0;
            if (reader_->fd >= 0 && reader_->read_at(offset, reader_->cache.data(), to_read, fd_got)) {
                if (fd_got < length)
                    throw Error(ErrorKind::io, "could not read package range", offset);
                reader_->cache_offset = offset;
                reader_->cache_len = fd_got;
                std::copy_n(reader_->cache.data(), length, output.data());
                return;
            }
#endif
            stream.clear();
            stream.seekg(static_cast<std::streamoff>(offset));
            stream.read(reinterpret_cast<char *>(reader_->cache.data()),
                        static_cast<std::streamsize>(to_read));
            const auto got = static_cast<std::size_t>(stream.gcount());
            if (got < length)
                throw Error(ErrorKind::io, "could not read package range", offset);
            reader_->cache_offset = offset;
            reader_->cache_len = got;
        }
        std::copy_n(reader_->cache.data() + (offset - reader_->cache_offset), length, output.data());
        return;
    }
#if REGML_DSI
    std::size_t fd_got = 0;
    if (reader_->fd >= 0 && reader_->read_at(offset, output.data(), length, fd_got)) {
        if (fd_got != length)
            throw Error(ErrorKind::io, "could not read package range", offset);
        return;
    }
#endif
    stream.clear();
    stream.seekg(static_cast<std::streamoff>(offset));
    stream.read(reinterpret_cast<char *>(output.data()), static_cast<std::streamsize>(length));
    if (!stream)
        throw Error(ErrorKind::io, "could not read package range", offset);
}
const Chunk *Package::find_chunk(std::string_view name) const noexcept {
    const auto it =
        std::find_if(chunks_.begin(), chunks_.end(), [name](const Chunk &c) { return c.name() == name; });
    return it == chunks_.end() ? nullptr : &*it;
}
void Package::parse(LoadLimits limits) {
    const auto header_bytes = read_bytes(0, std::min<std::size_t>(8, size_));
    const BinaryView header(header_bytes);
    const auto data_size = size_;
    header.require(0, 8);
    if (header.text(0, 4) != "FORM")
        throw Error(ErrorKind::malformed, "expected a GameMaker FORM container", 0);
    if (static_cast<std::size_t>(header.u32(4)) != size_ - 8)
        throw Error(ErrorKind::malformed, "FORM length does not match file size (strict inspection)", 4);
    auto valid_chunk_header = [&](std::size_t offset) {
        if (offset > size_ || size_ - offset < 8)
            return false;
        const auto candidate = read_bytes(offset, 8);
        const BinaryView view(candidate, offset);
        for (std::size_t i = 0; i < 4; ++i) {
            const auto byte = view.u8(i);
            if (byte < 0x20 || byte > 0x7e)
                return false;
        }
        return view.u32(4) <= size_ - offset - 8;
    };
    std::size_t chunk_start = 8;
    if (!valid_chunk_header(chunk_start) && valid_chunk_header(16)) {
        gmrt_ = true;
        chunk_start = 16;
    }
    if (gmrt_) {
        GeneralInfo info;
        info.bytecode_version = 17;
        info.reported_version[0] = 2;
        info_ = info;
    }
    std::unordered_set<std::string> seen;
    for (std::size_t offset = chunk_start; offset < data_size;) {
        if (chunks_.size() >= limits.max_chunks)
            throw Error(ErrorKind::unsupported, "chunk count exceeds configured limit", offset);
        if (offset > data_size || 8 > data_size - offset)
            throw Error(ErrorKind::malformed, "truncated chunk header", offset);
        const auto record = read_bytes(offset, 8);
        const BinaryView chunk_header(record, offset);
        Chunk c;
        for (std::size_t i = 0; i < 4; ++i) {
            const auto byte = chunk_header.u8(i);
            if (byte < 0x20 || byte > 0x7e)
                throw Error(ErrorKind::malformed, "invalid chunk tag", offset + i);
            c.tag[i] = static_cast<char>(byte);
        }
        c.header_offset = offset;
        c.data_offset = offset + 8;
        c.size = chunk_header.u32(4);
        if (c.data_offset > data_size || c.size > data_size - c.data_offset)
            throw Error(ErrorKind::malformed, "chunk data exceeds package bounds", offset + 4);
        if (!seen.emplace(c.name()).second)
            throw Error(ErrorKind::unsupported, "duplicate chunk tags are not supported", offset);
        chunks_.push_back(c);
        // chunk sizes already include their padding
        offset = c.data_offset + c.size;
    }
    if (const auto *c = find_chunk("GEN8"))
        parse_info(*c);
    if (const auto *c = find_chunk("STRG"); c && !gmrt_ && info_ && info_->has_known_prefix)
        parse_strings(*c, limits);
    if (const auto *c = find_chunk("TAGS");
        c && !gmrt_ && info_ && info_->has_known_prefix && !strings_.empty())
        parse_asset_tags(*c, limits);
    if (const auto *c = find_chunk("TGIN");
        c && !gmrt_ && info_ && info_->has_known_prefix && !strings_.empty())
        parse_texture_groups(*c, limits);
    if (info_ && info_->has_known_prefix) {
        if (info_->name_pointer != 0)
            (void)string_pointer(info_->name_pointer);
        if (info_->display_name_pointer != 0)
            (void)string_pointer(info_->display_name_pointer);
        if (const auto *c = find_chunk("CODE"))
            parse_code(*c, limits);
    }
}
void Package::parse_info(const Chunk &c) {
    const auto bytes = read_bytes(c.data_offset, c.size);
    const BinaryView data(bytes, c.data_offset);
    data.require(0, 4);
    GeneralInfo info;
    info.debugger_disabled = data.u8(0) != 0;
    info.bytecode_version = data.u8(1);
    if (info.bytecode_version >= 14 && info.bytecode_version <= 17) {
        data.require(0, 104);
        info.game_id = data.u32(20);
        info.name_pointer = data.u32(40);
        for (std::size_t i = 0; i < 4; ++i)
            info.reported_version[i] = data.u32(44 + 4 * i);
        info.width = data.u32(60);
        info.height = data.u32(64);
        info.display_name_pointer = data.u32(100);
        info.has_known_prefix = true;
        if (info.reported_version[0] >= 2 && data.size() >= 132) {
            const auto room_count = static_cast<std::size_t>(data.u32(128));
            if (room_count <= (data.size() - 132) / 4) {
                const auto fps_offset = 132 + room_count * 4 + 5 * sizeof(std::uint64_t);
                if (fps_offset <= data.size() && data.size() - fps_offset >= sizeof(float)) {
                    const auto game_speed = regml::bit_cast<float>(data.u32(fps_offset));
                    if (std::isfinite(game_speed) && game_speed >= 1.0f && game_speed <= 1000.0f)
                        info.game_speed = game_speed;
                }
            }
        }
    }
    info_ = info;
}
std::size_t Package::list_count(const Chunk &c, LoadLimits limits) const {
    if (c.size < 4)
        throw Error(ErrorKind::malformed, "resource pointer table is truncated", c.data_offset);
    const auto prefix = read_bytes(c.data_offset, 4);
    const BinaryView data(prefix, c.data_offset);
    const auto count = static_cast<std::size_t>(data.u32(0));
    if (count > limits.max_entries)
        throw Error(ErrorKind::unsupported, "resource count exceeds configured limit", c.data_offset);
    if (count > (c.size - 4) / 4)
        throw Error(ErrorKind::malformed, "resource pointer table is truncated", c.data_offset);
    return count;
}
// Text is drawn a byte at a time with fonts of up to 256 glyphs, and the string built-ins count
// bytes. A string whose characters are all U+00FF or below (Spanish: á, é, ñ, ¿, ¡) is stored as
// Latin-1, one byte a character; anything else (Japanese) stays UTF-8 as it was.
// Returns the new length; the text stays NUL-terminated.
static std::size_t latin1_from_utf8(char *text, std::size_t length) noexcept {
    std::size_t i = 0;
    while (i < length && static_cast<unsigned char>(text[i]) < 0x80)
        ++i;
    if (i == length)
        return length;
    for (std::size_t k = i; k < length; ++k) {
        const auto b = static_cast<unsigned char>(text[k]);
        if (b < 0x80)
            continue;
        if ((b != 0xC2 && b != 0xC3) || k + 1 >= length ||
            (static_cast<unsigned char>(text[k + 1]) & 0xC0) != 0x80)
            return length;
        ++k;
    }
    std::size_t out = i;
    for (std::size_t k = i; k < length; ++k) {
        const auto b = static_cast<unsigned char>(text[k]);
        if (b < 0x80) {
            text[out++] = static_cast<char>(b);
        } else {
            text[out++] = static_cast<char>(((b & 0x03) << 6) | (static_cast<unsigned char>(text[k + 1]) & 0x3F));
            ++k;
        }
    }
    text[out] = '\0';
    return out;
}
void Package::parse_strings(const Chunk &c, LoadLimits limits) {
    const auto count = list_count(c, limits);
    const auto records_start = c.data_offset + 4 + 4 * count;
#if REGML_WII || REGML_LOW_MEMORY
    if (bytes_.empty()) {
        if (count == 0)
            return;
        auto pointer_bytes = read_bytes(c.data_offset + 4, 4 * count);
        const BinaryView ptr_table(pointer_bytes, c.data_offset + 4);
        strings_.reserve(count);
        string_lookup_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto absolute_pointer = static_cast<std::size_t>(ptr_table.u32(i * 4));
            if (absolute_pointer < c.data_offset)
                throw Error(ErrorKind::malformed, "STRG pointer precedes its chunk", absolute_pointer);
            if (absolute_pointer < records_start)
                throw Error(ErrorKind::malformed, "STRG pointer targets the pointer table",
                            c.data_offset + 4 + i * 4);
            const auto local_pointer = absolute_pointer - c.data_offset;
            if (local_pointer > c.size || c.size - local_pointer < 4)
                throw Error(ErrorKind::malformed, "STRG reference leaves its chunk", absolute_pointer);
            if (absolute_pointer > std::numeric_limits<std::uint32_t>::max() ||
                absolute_pointer > std::numeric_limits<std::uint32_t>::max() - 4 ||
                i > std::numeric_limits<std::uint32_t>::max())
                throw Error(ErrorKind::unsupported, "STRG entry exceeds 32-bit address range",
                            absolute_pointer);
            strings_.push_back({static_cast<std::uint32_t>(absolute_pointer), 0});
            string_lookup_.push_back(static_cast<std::uint32_t>(i));
        }
        std::vector<std::uint8_t>{}.swap(pointer_bytes);
        std::sort(string_lookup_.begin(), string_lookup_.end(),
                  [&](std::uint32_t left, std::uint32_t right) {
                      return strings_[left].record_offset < strings_[right].record_offset;
                  });
        std::vector<std::uint8_t> window(65536);
        std::size_t win_start = 0, win_end = 0;
        const std::size_t chunk_end = c.data_offset + c.size;
        auto read_window = [&](std::size_t abs_offset, std::uint8_t *dst, std::size_t len) {
            if (len == 0)
                return;
            if (abs_offset >= win_start && abs_offset <= win_end && len <= win_end - abs_offset) {
                std::copy_n(window.data() + (abs_offset - win_start), len, dst);
                return;
            }
            if (len <= window.size()) {
                const std::size_t avail = std::min(window.size(), chunk_end - abs_offset);
                read_into(abs_offset, std::span<std::uint8_t>(window.data(), avail));
                win_start = abs_offset;
                win_end = abs_offset + avail;
                std::copy_n(window.data(), len, dst);
                return;
            }
            read_into(abs_offset, std::span<std::uint8_t>(dst, len));
        };
        std::size_t compact_size = 0;
        for (const auto idx : string_lookup_) {
            auto &record = strings_[idx];
            const auto abs_ptr = static_cast<std::size_t>(record.record_offset);
            const auto local_pointer = abs_ptr - c.data_offset;
            std::array<std::uint8_t, 4> len_buf{};
            read_window(abs_ptr, len_buf.data(), len_buf.size());
            const auto length = static_cast<std::size_t>(BinaryView(len_buf, abs_ptr).u32(0));
            if (length > c.size - local_pointer - 4 || c.size - local_pointer - 4 - length < 1)
                throw Error(ErrorKind::malformed, "STRG reference leaves its chunk", abs_ptr);
            std::uint8_t nul = 1;
            read_window(abs_ptr + 4 + length, &nul, 1);
            if (nul != 0)
                throw Error(ErrorKind::malformed, "STRG string has no NUL terminator", abs_ptr + 4 + length);
            if (length > std::numeric_limits<std::uint32_t>::max())
                throw Error(ErrorKind::unsupported, "STRG entry exceeds 32-bit address range", abs_ptr);
            if (length + 1 > std::numeric_limits<std::size_t>::max() - compact_size)
                throw Error(ErrorKind::unsupported, "STRG strings exceed addressable memory", abs_ptr);
            record.length = static_cast<std::uint32_t>(length);
            compact_size += length + 1;
        }
#if REGML_LAZY_STRINGS
        {
            auto lazy = std::make_shared<LazyStrings>();
            lazy->text.assign(count, nullptr);
            constexpr std::size_t kPageBytes = 4096;
            std::size_t page_start = 0;
            for (std::size_t pos = 0; pos < string_lookup_.size(); ++pos) {
                const auto at = static_cast<std::size_t>(strings_[string_lookup_[pos]].record_offset);
                if (pos == 0 || at - page_start >= kPageBytes) {
                    lazy->page_first.push_back(static_cast<std::uint32_t>(pos));
                    page_start = at;
                }
            }
            lazy_strings_ = std::move(lazy);
            std::vector<std::uint8_t>{}.swap(window);
            bool in_order = true;
            for (std::size_t i = 0; i < string_lookup_.size() && in_order; ++i)
                in_order = string_lookup_[i] == i;
            if (in_order)
                std::vector<std::uint32_t>{}.swap(string_lookup_);
            return;
        }
#endif
        string_data_.resize(compact_size);
        string_data_offsets_.resize(count);
        std::size_t write_pos = 0;
        for (const auto idx : string_lookup_) {
            auto &record = strings_[idx];
            string_data_offsets_[idx] = write_pos;
            const auto len_with_nul = static_cast<std::size_t>(record.length) + 1;
            read_window(static_cast<std::size_t>(record.record_offset) + 4,
                        reinterpret_cast<std::uint8_t *>(string_data_.data() + write_pos), len_with_nul);
            record.length = static_cast<std::uint32_t>(latin1_from_utf8(string_data_.data() + write_pos, record.length));
            write_pos += len_with_nul;
        }
        return;
    }
#endif
    std::vector<std::uint8_t> file_chunk;
    std::span<const std::uint8_t> chunk_bytes;
    if (bytes_.empty()) {
        // one long read is much faster than thousands of seeks on console storage
        file_chunk = read_bytes(c.data_offset, c.size);
        chunk_bytes = file_chunk;
    } else {
        chunk_bytes = std::span<const std::uint8_t>(bytes_).subspan(c.data_offset, c.size);
    }
    const BinaryView data(chunk_bytes, c.data_offset);
    strings_.reserve(count);
    string_lookup_.reserve(count);
    std::size_t compact_size = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto field = 4 + i * 4;
        const auto pointer = static_cast<std::size_t>(data.u32(field));
        const auto absolute_pointer = pointer;
        if (absolute_pointer < c.data_offset)
            throw Error(ErrorKind::malformed, "STRG pointer precedes its chunk", absolute_pointer);
        const auto local_pointer = absolute_pointer - c.data_offset;
        if (absolute_pointer < records_start)
            throw Error(ErrorKind::malformed, "STRG pointer targets the pointer table",
                        c.data_offset + field);
        if (local_pointer > data.size() || data.size() - local_pointer < 4)
            throw Error(ErrorKind::malformed, "STRG reference leaves its chunk", absolute_pointer);
        const auto length = static_cast<std::size_t>(data.u32(local_pointer));
        if (length > data.size() - local_pointer - 4 || data.size() - local_pointer - 4 - length < 1)
            throw Error(ErrorKind::malformed, "STRG reference leaves its chunk", absolute_pointer);
        if (data.u8(local_pointer + 4 + length) != 0)
            throw Error(ErrorKind::malformed, "STRG string has no NUL terminator",
                        absolute_pointer + 4 + length);
        if (absolute_pointer > std::numeric_limits<std::uint32_t>::max() ||
            length > std::numeric_limits<std::uint32_t>::max() ||
            absolute_pointer > std::numeric_limits<std::uint32_t>::max() - 4 ||
            i > std::numeric_limits<std::uint32_t>::max())
            throw Error(ErrorKind::unsupported, "STRG entry exceeds 32-bit address range", absolute_pointer);
        if (length + 1 > std::numeric_limits<std::size_t>::max() - compact_size)
            throw Error(ErrorKind::unsupported, "STRG strings exceed addressable memory", absolute_pointer);
        compact_size += length + 1;
        strings_.push_back(
            {static_cast<std::uint32_t>(absolute_pointer), static_cast<std::uint32_t>(length)});
        // STRG pointers include the length prefix; the other string pointers don't
        string_lookup_.push_back(static_cast<std::uint32_t>(i));
    }
    std::sort(string_lookup_.begin(), string_lookup_.end(), [&](std::uint32_t left, std::uint32_t right) {
        return strings_[left].record_offset < strings_[right].record_offset;
    });
    if (bytes_.empty()) {
        string_data_.reserve(compact_size);
        string_data_offsets_.reserve(count);
        for (auto &record : strings_) {
            const auto local = static_cast<std::size_t>(record.record_offset) - c.data_offset;
            const auto at = string_data_.size();
            string_data_offsets_.push_back(at);
            const auto contents = data.slice(local + 4, static_cast<std::size_t>(record.length) + 1).bytes();
            string_data_.insert(string_data_.end(), reinterpret_cast<const char *>(contents.data()),
                                reinterpret_cast<const char *>(contents.data() + contents.size()));
            record.length = static_cast<std::uint32_t>(latin1_from_utf8(string_data_.data() + at, record.length));
        }
    }
}
void Package::parse_asset_tags(const Chunk &c, LoadLimits limits) {
    const auto bytes = read_bytes(c.data_offset, c.size);
    const BinaryView data(bytes, c.data_offset);
    data.require(0, 8);
    // TAGS v1 stores the tag-name string pointers, followed by a pointer list
    // of asset records. Each record contains a packed type/index handle and a
    // list of string pointers for its tags.
    if (data.u32(0) != 1)
        return;
    const auto tag_name_count = static_cast<std::size_t>(data.u32(4));
    if (tag_name_count > limits.max_entries || tag_name_count > (data.size() - 8) / 4)
        throw Error(ErrorKind::malformed, "TAGS name pointer table is invalid", c.data_offset + 4);
    for (std::size_t i = 0; i < tag_name_count; ++i)
        (void)string_pointer(data.u32(8 + i * 4));

    const auto asset_count_offset = 8 + tag_name_count * 4;
    data.require(asset_count_offset, 4);
    const auto asset_count = static_cast<std::size_t>(data.u32(asset_count_offset));
    if (asset_count > limits.max_entries || asset_count > (data.size() - asset_count_offset - 4) / 4)
        throw Error(ErrorKind::malformed, "TAGS asset pointer table is invalid",
                    c.data_offset + asset_count_offset);
    const auto asset_pointers_offset = asset_count_offset + 4;
    const auto records_offset = asset_pointers_offset + asset_count * 4;
    for (std::size_t i = 0; i < asset_count; ++i) {
        const auto pointer = static_cast<std::size_t>(data.u32(asset_pointers_offset + i * 4));
        if (pointer < c.data_offset || pointer - c.data_offset < records_offset)
            throw Error(ErrorKind::malformed, "TAGS asset record precedes the record table", pointer);
        const auto record_offset = pointer - c.data_offset;
        data.require(record_offset, 8);
        const auto handle = data.u32(record_offset);
        const auto tag_count = static_cast<std::size_t>(data.u32(record_offset + 4));
        if (tag_count > limits.max_entries || tag_count > (data.size() - record_offset - 8) / 4)
            throw Error(ErrorKind::malformed, "TAGS asset record is invalid", pointer + 4);
        std::vector<std::string_view> tags;
        tags.reserve(tag_count);
        for (std::size_t tag = 0; tag < tag_count; ++tag)
            tags.push_back(string_pointer(data.u32(record_offset + 8 + tag * 4)));
        asset_tags_.insert_or_assign(handle, std::move(tags));
    }
}
void Package::parse_texture_groups(const Chunk &c, LoadLimits limits) {
    const auto bytes = read_bytes(c.data_offset, c.size);
    const BinaryView data(bytes, c.data_offset);
    data.require(0, 8);
    if (data.u32(0) != 1)
        return;
    const auto group_count = static_cast<std::size_t>(data.u32(4));
    if (group_count > limits.max_entries || group_count > (data.size() - 8) / 4)
        throw Error(ErrorKind::malformed, "TGIN group pointer table is invalid", c.data_offset + 4);
    const auto records_offset = 8 + group_count * 4;
    for (std::size_t i = 0; i < group_count; ++i) {
        const auto pointer = static_cast<std::size_t>(data.u32(8 + i * 4));
        if (pointer < c.data_offset || pointer - c.data_offset < records_offset)
            throw Error(ErrorKind::malformed, "TGIN group record precedes the record table", pointer);
        const auto record_offset = pointer - c.data_offset;
        data.require(record_offset, 24);
        const auto name = string_pointer(data.u32(record_offset));
        const auto pages_pointer = static_cast<std::size_t>(data.u32(record_offset + 16));
        std::vector<std::uint32_t> pages;
        if (pages_pointer) {
            if (pages_pointer < c.data_offset || pages_pointer - c.data_offset < records_offset)
                throw Error(ErrorKind::malformed, "TGIN texture page list precedes the record table",
                            pages_pointer);
            const auto list_offset = pages_pointer - c.data_offset;
            data.require(list_offset, 4);
            const auto page_count = static_cast<std::size_t>(data.u32(list_offset));
            if (page_count > limits.max_entries || page_count > (data.size() - list_offset - 4) / 4)
                throw Error(ErrorKind::malformed, "TGIN texture page list is invalid", pages_pointer);
            pages.reserve(page_count);
            for (std::size_t page = 0; page < page_count; ++page)
                pages.push_back(data.u32(list_offset + 4 + page * 4));
        }
        texture_groups_.insert_or_assign(std::string(name), std::move(pages));
    }
}
void Package::parse_code(const Chunk &c, LoadLimits limits) {
    const auto count = list_count(c, limits);
    const auto records_start = c.data_offset + 4 + 4 * count;
    // CODE can be huge, but the pointer table is small. read each fixed-size
    // header on its own so file-backed loads don't copy all of CODE again
    const auto pointers = read_bytes(c.data_offset, 4 + 4 * count);
    const BinaryView table(pointers, c.data_offset);
    code_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto field = 4 + 4 * i;
        const auto pointer = static_cast<std::size_t>(table.u32(field));
        const auto absolute_pointer = pointer;
        if (absolute_pointer < c.data_offset)
            throw Error(ErrorKind::malformed, "CODE pointer precedes its chunk", absolute_pointer);
        const auto local_pointer = absolute_pointer - c.data_offset;
        const bool old = info_->bytecode_version == 14;
        const auto header_size = old ? 8U : 20U;
        if (absolute_pointer < records_start)
            throw Error(ErrorKind::malformed, "CODE entry targets the pointer table", c.data_offset + field);
        if (local_pointer > c.size || header_size > c.size - local_pointer)
            throw Error(ErrorKind::malformed, "CODE reference leaves its chunk", absolute_pointer);
        std::array<std::uint8_t, 20> header_storage{};
        std::span<const std::uint8_t> header_view;
        if (!bytes_.empty())
            header_view = std::span<const std::uint8_t>(bytes_).subspan(absolute_pointer, header_size);
        else {
            read_into(absolute_pointer, std::span<std::uint8_t>(header_storage.data(), header_size));
            header_view = std::span<const std::uint8_t>(header_storage.data(), header_size);
        }
        const BinaryView data(header_view, absolute_pointer);
        CodeEntry entry;
        entry.record_offset = absolute_pointer;
        entry.name_pointer = data.u32(0);
        if (entry.name_pointer != 0)
            (void)string_pointer(entry.name_pointer);
        entry.bytecode_length = data.u32(4);
        if (old)
            entry.bytecode_offset = absolute_pointer + 8;
        else {
            entry.locals = data.u16(8);
            const auto args = data.u16(10);
            entry.arguments = static_cast<std::uint16_t>(args & 0x7fff);
            entry.locals_flag = (args & 0x8000) != 0;
            const auto target = static_cast<std::int64_t>(absolute_pointer + 12) + data.i32(12);
            if (target < 0 || static_cast<std::uint64_t>(target) > size())
                throw Error(ErrorKind::malformed, "CODE relative bytecode address is out of bounds",
                            absolute_pointer + 12);
            entry.bytecode_offset = static_cast<std::size_t>(target);
            entry.entry_offset = data.u32(16);
        }
        if (entry.bytecode_offset < c.data_offset || entry.bytecode_offset - c.data_offset > c.size ||
            entry.bytecode_length > c.size - (entry.bytecode_offset - c.data_offset))
            throw Error(ErrorKind::malformed, "CODE bytecode leaves its chunk", entry.bytecode_offset);
        if (entry.bytecode_length % 4 != 0 || entry.entry_offset % 4 != 0 ||
            entry.entry_offset > entry.bytecode_length)
            throw Error(ErrorKind::malformed, "CODE length/entry offset is not a valid word range",
                        absolute_pointer + 4);
        if (entry.bytecode_offset < records_start)
            throw Error(ErrorKind::malformed, "CODE bytecode targets the pointer table",
                        c.data_offset + field);
        code_.push_back(entry);
    }
}
std::string_view Package::string_at(std::size_t index) const {
    if (index >= strings_.size())
        throw Error(ErrorKind::usage, "string index is out of range");
    const auto &record = strings_[index];
    if (!bytes_.empty())
        return {reinterpret_cast<const char *>(bytes_.data() + record.record_offset + 4), record.length};
#if REGML_LAZY_STRINGS
    if (lazy_strings_) {
        const char *text = lazy_strings_->text[index];
        if (!text)
            text = load_string_page(index);
        return {text, record.length};
    }
#endif
    return {string_data_.data() + string_data_offsets_[index], record.length};
}
#if REGML_LAZY_STRINGS
std::size_t g_lazy_string_bytes = 0;
const char *Package::load_string_page(std::size_t index) const {
    auto &lazy = *lazy_strings_;
    const auto offset = strings_[index].record_offset;
    // position of the string in file order, then the page that holds it
    const auto pos = string_position(offset);
    const auto page = static_cast<std::size_t>(
        std::upper_bound(lazy.page_first.begin(), lazy.page_first.end(), static_cast<std::uint32_t>(pos)) -
        lazy.page_first.begin() - 1);
    const std::size_t first = lazy.page_first[page];
    const std::size_t last =
        (page + 1 < lazy.page_first.size() ? lazy.page_first[page + 1] : strings_.size()) - 1;
    // Strings that share a record (same offset) are in the run too; the span covers the furthest end.
    const auto start = static_cast<std::size_t>(strings_[string_at_position(first)].record_offset);
    std::size_t end = start;
    for (std::size_t p = first; p <= last; ++p) {
        const auto &r = strings_[string_at_position(p)];
        end = std::max(end, static_cast<std::size_t>(r.record_offset) + 4u + static_cast<std::size_t>(r.length) + 1u);
    }
    constexpr std::size_t kSlabBytes = 32 * 1024;
    const std::size_t bytes = end - start;
    char *block = nullptr;
    lazy.blocks.reserve(lazy.blocks.size() + 1);
    if (bytes > kSlabBytes / 2) {
        lazy.blocks.emplace_back(new char[bytes]);
        block = lazy.blocks.back().get();
        lazy.slab_bytes += bytes;
    } else {
        if (bytes > lazy.slab_left) {
            lazy.blocks.emplace_back(new char[kSlabBytes]);
            lazy.slab = lazy.blocks.back().get();
            lazy.slab_left = kSlabBytes;
            lazy.slab_bytes += kSlabBytes;
        }
        block = lazy.slab;
        lazy.slab += bytes;
        lazy.slab_left -= bytes;
    }
    read_into(start, std::span<std::uint8_t>(reinterpret_cast<std::uint8_t *>(block), bytes));
    for (std::size_t p = first; p <= last; ++p) {
        const auto i = string_at_position(p);
        const auto &r = strings_[i];
        const char *text = block + (r.record_offset - start) + 4;
        if (text[r.length] != '\0')
            throw Error(ErrorKind::malformed, "STRG string changed on disk", r.record_offset);
        lazy.text[i] = text;
    }
    // Strings that share a record are converted once (they are next to each other here).
    auto &records = const_cast<std::vector<StringRecord> &>(strings_);
    for (std::size_t p = first; p <= last; ++p) {
        const auto i = string_at_position(p);
        if (p > first && strings_[string_at_position(p - 1)].record_offset == strings_[i].record_offset) {
            records[i].length = strings_[string_at_position(p - 1)].length;
            continue;
        }
        records[i].length = static_cast<std::uint32_t>(
            latin1_from_utf8(const_cast<char *>(lazy.text[i]), static_cast<std::size_t>(strings_[i].length)));
    }
    lazy.loaded_bytes += bytes;
    g_lazy_string_bytes = lazy.slab_bytes;
    ++lazy.loaded_pages;
    return lazy.text[index];
}
#endif
void Package::read_string(std::size_t index, std::string &out) const {
    if (index >= strings_.size())
        throw Error(ErrorKind::usage, "string index is out of range");
#if REGML_LAZY_STRINGS
    if (lazy_strings_ && bytes_.empty() && !lazy_strings_->text[index]) {
        const auto &record = strings_[index];
        out.resize(record.length);
        read_into(static_cast<std::size_t>(record.record_offset) + 4,
                  std::span<std::uint8_t>(reinterpret_cast<std::uint8_t *>(out.data()), out.size()));
        out.resize(latin1_from_utf8(out.data(), out.size()));
        return;
    }
#endif
    out.assign(string_at(index));
}
std::size_t Package::string_text_bytes() const noexcept {
#if REGML_LAZY_STRINGS
    if (lazy_strings_)
        return lazy_strings_->loaded_bytes;
#endif
    return string_data_.size();
}
std::string_view Package::string_pointer(std::uint32_t pointer) const {
    if (pointer == 0)
        return {};
    const auto position = pointer < 4 ? strings_.size() : string_position(pointer - 4);
    if (position == strings_.size() || strings_[string_at_position(position)].record_offset + 4 != pointer)
        throw Error(ErrorKind::malformed, "string reference does not target a STRG string", pointer);
    return string_at(string_at_position(position));
}
std::vector<std::uint8_t> Package::code_bytes(std::size_t index) const {
    if (index >= code_.size())
        throw Error(ErrorKind::usage, "code index is out of range");
    const auto &c = code_[index];
    return read_bytes(c.bytecode_offset, c.bytecode_length);
}
std::string_view Package::code_name(std::size_t index) const {
    if (index >= code_.size())
        throw Error(ErrorKind::usage, "code index is out of range");
    return string_pointer(code_[index].name_pointer);
}
std::span<const std::string_view> Package::asset_tags(std::uint32_t asset_handle) const noexcept {
    const auto found = asset_tags_.find(asset_handle);
    if (found == asset_tags_.end())
        return {};
    return found->second;
}
bool Package::texture_group_exists(std::string_view name) const {
    return texture_groups_.contains(std::string(name));
}
std::span<const std::uint32_t> Package::texture_group_pages(std::string_view name) const {
    const auto found = texture_groups_.find(std::string(name));
    if (found == texture_groups_.end())
        return {};
    return found->second;
}
} // namespace regml
