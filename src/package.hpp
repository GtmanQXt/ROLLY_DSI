#pragma once
#include "binary_view.hpp"
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
// The DSi keeps the STRG text on the SD card and reads it a page at a time when first used.
#ifndef REGML_LAZY_STRINGS
#if REGML_DSI
#define REGML_LAZY_STRINGS 1
#else
#define REGML_LAZY_STRINGS 0
#endif
#endif
namespace regml {
#if REGML_LAZY_STRINGS
extern std::size_t g_lazy_string_bytes; // RAM the text read so far takes (slabs included)
#endif
struct LoadLimits {
    std::size_t max_file_bytes = 1024ULL * 1024 * 1024;
    std::size_t max_chunks = 4096;
    std::size_t max_entries = 1'000'000;
};
struct Chunk {
    std::array<char, 4> tag{};
    std::size_t header_offset = 0, data_offset = 0, size = 0;
    [[nodiscard]] std::string_view name() const noexcept { return {tag.data(), tag.size()}; }
};
struct GeneralInfo {
    bool debugger_disabled = false;
    std::uint8_t bytecode_version = 0;
    std::array<std::uint32_t, 4> reported_version{};
    std::uint32_t game_id = 0, name_pointer = 0, display_name_pointer = 0, width = 0, height = 0;
    float game_speed = 30.0f;
    bool has_known_prefix = false;
};
struct StringRecord {
    std::uint32_t record_offset = 0, length = 0;
};
struct CodeEntry {
    std::size_t record_offset = 0;
    std::uint32_t name_pointer = 0;
    std::size_t bytecode_offset = 0, bytecode_length = 0;
    std::uint16_t locals = 0, arguments = 0;
    bool locals_flag = false;
    std::uint32_t entry_offset = 0;
};
class Package {
  public:
    static Package load(const std::filesystem::path &path, LoadLimits limits = {});
    static Package from_bytes(std::vector<std::uint8_t> bytes, LoadLimits limits = {});
    [[nodiscard]] BinaryView view() const {
        if (bytes_.size() != size_)
            throw Error(ErrorKind::unsupported, "file-backed package has no contiguous view; use read_bytes");
        return BinaryView(bytes_);
    }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool is_gmrt() const noexcept { return gmrt_; }
    [[nodiscard]] std::vector<std::uint8_t> read_bytes(std::size_t offset, std::size_t length) const;
    void read_into(std::size_t offset, std::span<std::uint8_t> output) const;
    // read_into without the 64 KB read-ahead (30 ms from the DSi's SD card): for lone small reads.
    void read_small(std::size_t offset, std::span<std::uint8_t> output) const;
    [[nodiscard]] const std::vector<Chunk> &chunks() const noexcept { return chunks_; }
    [[nodiscard]] const Chunk *find_chunk(std::string_view name) const noexcept;
    [[nodiscard]] const std::optional<GeneralInfo> &general_info() const noexcept { return info_; }
    [[nodiscard]] const std::vector<StringRecord> &strings() const noexcept { return strings_; }
    [[nodiscard]] const std::vector<CodeEntry> &code() const noexcept { return code_; }
    [[nodiscard]] std::string_view string_at(std::size_t index) const;
    [[nodiscard]] std::string_view string_pointer(std::uint32_t pointer) const;
    // Copies one string without keeping its text page in RAM (reads the file when it is not there).
    void read_string(std::size_t index, std::string &out) const;
    // Bytes of STRG text held in RAM (all of it, unless the text is read on demand).
    [[nodiscard]] std::size_t string_text_bytes() const noexcept;
    [[nodiscard]] std::span<const std::string_view> asset_tags(std::uint32_t asset_handle) const noexcept;
    [[nodiscard]] bool texture_group_exists(std::string_view name) const;
    [[nodiscard]] std::span<const std::uint32_t> texture_group_pages(std::string_view name) const;
    [[nodiscard]] std::vector<std::uint8_t> code_bytes(std::size_t index) const;
    [[nodiscard]] std::string_view code_name(std::size_t index) const;

  private:
    struct FileReader;
    std::shared_ptr<FileReader> reader_;
    void parse(LoadLimits limits);
    void parse_strings(const Chunk &chunk, LoadLimits limits);
    void parse_asset_tags(const Chunk &chunk, LoadLimits limits);
    void parse_texture_groups(const Chunk &chunk, LoadLimits limits);
    void parse_info(const Chunk &chunk);
    void parse_code(const Chunk &chunk, LoadLimits limits);
    [[nodiscard]] std::size_t list_count(const Chunk &chunk, LoadLimits limits) const;
    std::vector<std::uint8_t> bytes_;
    std::size_t string_chunk_offset_ = 0;
    std::filesystem::path source_path_;
    std::size_t size_ = 0;
    bool gmrt_ = false;
    std::vector<Chunk> chunks_;
    std::optional<GeneralInfo> info_;
    std::vector<StringRecord> strings_;
    std::vector<char> string_data_;
    std::vector<std::size_t> string_data_offsets_;
    // STRG record indices are enough for the sorted pointer lookup; storing
    // another pointer for each one would cost 4 bytes per string
    std::vector<std::uint32_t> string_lookup_;
    // Empty when the strings are in file order already (the usual file): the position is the index.
    [[nodiscard]] std::size_t string_at_position(std::size_t position) const noexcept {
        return string_lookup_.empty() ? position : string_lookup_[position];
    }
    // The first position whose record is not before `offset`.
    [[nodiscard]] std::size_t string_position(std::size_t offset) const noexcept {
        std::size_t low = 0, count = strings_.size();
        while (count > 0) {
            const auto half = count / 2;
            if (strings_[string_at_position(low + half)].record_offset < offset) {
                low += half + 1;
                count -= half + 1;
            } else {
                count = half;
            }
        }
        return low;
    }
#if REGML_LAZY_STRINGS
    // Text read on demand: a page is a run of strings, in file order, spanning about 4 KB. A page
    // once read stays (the VM hands out views into it), so this grows with the text the game used.
    struct LazyStrings {
        std::vector<const char *> text;         // per string; nullptr until its page is read
        std::vector<std::uint32_t> page_first;  // per page: first position in string_lookup_
        // Pages are packed into 32 KB slabs: a page read mid-game then pins one big block instead
        // of many 4 KB ones scattered through the heap (which left no room for a room's arrays).
        std::vector<std::unique_ptr<char[]>> blocks;
        char *slab = nullptr;
        std::size_t slab_left = 0;
        std::size_t loaded_bytes = 0, loaded_pages = 0, slab_bytes = 0;
    };
    std::shared_ptr<LazyStrings> lazy_strings_;
    const char *load_string_page(std::size_t index) const;
#endif
    std::vector<CodeEntry> code_;
    std::unordered_map<std::uint32_t, std::vector<std::string_view>> asset_tags_;
    std::unordered_map<std::string, std::vector<std::uint32_t>> texture_groups_;
};
} // namespace regml
