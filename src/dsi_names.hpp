#pragma once
// The names of the DSi's files. The packs were regml-dsi.* and the folder of the SD card sd:/reGML up to
// v77: both still work, the new ones first.
#include <filesystem>
#include <string>
#include <system_error>

namespace regml {
// rolly-dsi.<kind> in dir, or the old regml-dsi.<kind> when only that one is there.
inline std::filesystem::path dsi_pack_file(const std::filesystem::path &dir, const char *kind) {
    std::error_code ec;
    const auto path = dir / (std::string("rolly-dsi.") + kind);
    if (!std::filesystem::exists(path, ec) || ec) {
        const auto old = dir / (std::string("regml-dsi.") + kind);
        if (std::filesystem::exists(old, ec) && !ec)
            return old;
    }
    return path;
}
} // namespace regml
