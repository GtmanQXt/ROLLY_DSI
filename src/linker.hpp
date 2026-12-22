#pragma once
#include "decoder.hpp"
#include "package.hpp"
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
namespace regml {
struct PackageSymbol {
    std::string_view name;
    std::int32_t instance_type = 0, variable_id = 0;
    std::uint32_t occurrences = 0, first_address = 0;
};
struct LinkedPackage {
    struct ReferenceBinding {
        std::uint32_t address, symbol;
        bool optional_function = false;
    };
    struct ProgramReferenceRange {
        std::uint32_t offset = 0, count = 0;
    };
    std::vector<Program> programs;
    // v17 puts several code entries in one shared CODE blob
    // these maps share the decoded program but keep each code entry's index
    std::vector<std::size_t> code_to_program;
    std::vector<std::size_t> program_code_entries;
    bool shared_code = false;
    std::vector<std::uint32_t> reference_symbols;
    std::vector<std::uint32_t> reference_addresses;
    std::vector<ProgramReferenceRange> program_reference_ranges;
    // pack_references(): the same table in a quarter of the room (Undertale has 320,000 references:
    // 2.5 MB as two 32-bit arrays). Symbols in 16 bits; which instructions refer to one is told by
    // the instructions themselves as a program is decoded. Only the big programs, which run from a
    // window over the file, need to find one by its address: for those, the distance in words
    // from each reference to the next, with the whole address of one in 64.
    struct StreamedReferences {
        std::uint32_t program = 0, first = 0, checkpoint = 0;
    };
    bool references_packed = false;
    std::vector<std::uint16_t> packed_symbols;
    std::vector<std::uint8_t> streamed_steps;             // 255: in streamed_long_steps
    std::vector<std::uint32_t> streamed_checkpoints;      // word offsets in the program
    std::vector<std::pair<std::uint32_t, std::uint32_t>> streamed_long_steps; // position, words
    std::vector<StreamedReferences> streamed_references;  // by program
    static constexpr std::size_t streamed_program_bytes = 32768; // longer programs are not decoded whole
    bool pack_references();
    [[nodiscard]] std::uint32_t packed_symbol(std::size_t binding) const {
        const auto symbol = packed_symbols[binding];
        return symbol == 0xffffu ? Instruction::no_symbol : symbol;
    }
    // The symbol the instruction at byte `pc` of a big program refers to (no_symbol if none).
    [[nodiscard]] std::uint32_t streamed_symbol(std::size_t program_index, std::size_t pc) const;
    bool lazy_programs = false;
    std::size_t decoded_program_bytes = 0;
    std::array<std::size_t, 64> recent_programs{};
    std::size_t recent_program_count = 0, recent_program_cursor = 0;
    Program &program(const Package &package, std::size_t index);
    [[nodiscard]] const Program &program_skeleton(std::size_t index) const {
        const auto program_index = shared_code ? code_to_program.at(index) : index;
        return programs.at(program_index);
    }
    [[nodiscard]] Instruction decode_streamed_instruction(const Package &package,
                                                          std::size_t code_index,
                                                          std::size_t pc,
                                                          std::vector<std::uint8_t> &window,
                                                          std::size_t &window_offset) const;
    void release_program(std::size_t program_index);
    // force: release even under the budget. emergency (out of RAM): keep only the active programs,
    // not the recently used ones.
    void release_programs(std::span<const std::size_t> active_programs = {}, bool force = false,
                          bool emergency = false);
    // True when decoded programs should be released: on DSi they stay decoded while memory
    // allows, because re-decoding a script means reading it again from the SD card.
    [[nodiscard]] bool program_budget_exceeded() const noexcept;
    std::vector<PackageSymbol> variables, functions;
    // chain words store addresses, not symbol IDs
    std::unordered_map<std::size_t, std::size_t> variable_at, function_at;
    std::size_t instruction_count = 0;
};
// link package symbols for bytecode 15, 16, and 17
LinkedPackage link_legacy_package(const Package &package,
                                  LoadLimits limits = {},
                                  bool retain_audit_maps = true,
                                  bool build_instruction_index = true,
                                  bool lazy_programs = false);
} // namespace regml
