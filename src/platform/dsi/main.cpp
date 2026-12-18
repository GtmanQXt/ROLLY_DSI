#include "fs_compat.hpp"
#include "lookup.hpp"
#include "platform/dsi/fast_stack.hpp"
#include "platform/dsi/gpu.hpp"
#include "platform/dsi/subtext.hpp"
#include "play.hpp"
#include <cctype>
#include <chrono>
#include <cmath>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if !REGML_BLOCKSDS
#include <dvm.h>
#endif
#include <exception>
#include <fat.h>
#if REGML_BLOCKSDS
#include <dirent.h>
#include <fcntl.h>
#include <filesystem.h>
#endif
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nds.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#if REGML_BLOCKSDS
namespace regml {
void dsi_install_crash_handler();
void dsi_profiler_start();
bool dsi_profiler_save(const char *path);
std::string g_dsi_profile_path;
}
#endif

extern "C" const unsigned int __stacksize__ = 256 * 1024;

namespace {

#if REGML_BLOCKSDS
// BlocksDS: fatInitDefault() already mounts the DSi SD card as "sd:" and the flashcard as "fat:".
inline bool pmMainLoop() noexcept { return true; }
bool mount_twl_sd_fallback() noexcept { return false; }
#else
bool mount_twl_sd_fallback() noexcept {
    blkInit();
    if (!blkDevInit(BlkDevice_TwlSdCard) || !blkDevIsPresent(BlkDevice_TwlSdCard)) {
        return false;
    }
    struct TwlSdDisc final : DvmDisc {
        static void destroy_fn(DvmDisc *) {}
        static bool read_fn(DvmDisc *, void *buf, sec_t sector, sec_t count) {
            return blkDevReadSectors(BlkDevice_TwlSdCard, buf, sector, count);
        }
        static bool write_fn(DvmDisc *, const void *buf, sec_t sector, sec_t count) {
            return blkDevWriteSectors(BlkDevice_TwlSdCard, buf, sector, count);
        }
        static void flush_fn(DvmDisc *) {}
    };
    static const DvmDiscIface kIface = {
        TwlSdDisc::destroy_fn,
        TwlSdDisc::read_fn,
        TwlSdDisc::write_fn,
        TwlSdDisc::flush_fn,
    };
    static TwlSdDisc raw_disc{};
    raw_disc.vt = &kIface;
    raw_disc.io_type = 0x44535754; // 'TWSD'
    raw_disc.features = FEATURE_MEDIUM_CANREAD | FEATURE_MEDIUM_CANWRITE;
    raw_disc.num_users = 1;
    raw_disc.sector_shift = 9;
    raw_disc.num_sectors = 0xFFFFFFFFu;
    DvmDisc *cached = dvmDiscCacheCreate(&raw_disc, 32, 8);
    if (!cached) {
        return false;
    }
    const unsigned mounted = dvmProbeMountDisc("sd", cached);
    if (mounted == 0) {
        dvmDiscRemoveUser(cached);
        return false;
    }
    chdir("sd:/");
    return true;
}
#endif

void wait_for_key_press() noexcept {
#if REGML_BLOCKSDS
    regml::dsi_subtext_release_console();
#endif
    std::printf("\nPress any button to exit...\n");
    std::fflush(stdout);
    scanKeys();
    swiWaitForVBlank();
    while (pmMainLoop()) {
        scanKeys();
        if (keysDown() != 0u) {
            break;
        }
        swiWaitForVBlank();
    }
}

// The throwing std::filesystem::exists() aborts the launch when a drive is not mounted
// (for example "sd:" on a DS-mode flashcard), so always use the error_code overload.
bool path_exists(const std::filesystem::path &path) noexcept {
    std::error_code ec;
    return std::filesystem::exists(path, ec) && !ec;
}

#if REGML_BLOCKSDS
// Whether the .nds at `path` is the program now running: same game code and header CRC as the
// header the launcher loaded, and it carries a NitroFS file table.
bool is_running_rom(const char *path) noexcept {
    const int fd = ::open(path, O_RDONLY);
    if (fd < 0)
        return false;
    unsigned char header[0x160];
    const bool read_all = ::read(fd, header, sizeof header) == static_cast<ssize_t>(sizeof header);
    ::close(fd);
    if (!read_all)
        return false;
    const tNDSHeader &own = isDSiMode() ? __DSiHeader->ndshdr : *__NDSHeader;
    std::uint16_t crc = 0;
    std::uint32_t fnt_size = 0;
    std::memcpy(&crc, header + 0x15E, sizeof crc);
    std::memcpy(&fnt_size, header + 0x44, sizeof fnt_size);
    return std::memcmp(header + 0x0C, own.gameCode, 4) == 0 && crc == own.headerCRC16 && fnt_size != 0;
}

// Mounts the files packed inside this .nds as nitro:/. BlocksDS finds the .nds from argv[0], which
// the launcher (or, on the DSi, its device list) provides; if that fails, look for this ROM on the
// SD card by its header.
bool mount_nitrofs() noexcept {
    if (nitroFSInit(nullptr))
        return true;
    for (const char *folder : {"sd:/", "sd:/roms/nds/", "sd:/nds/", "sd:/_nds/"}) {
        DIR *dir = ::opendir(folder);
        if (!dir)
            continue;
        while (const dirent *entry = ::readdir(dir)) {
            const std::string name = entry->d_name;
            if (name.size() < 5)
                continue;
            std::string extension = name.substr(name.size() - 4);
            for (auto &c : extension)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (extension != ".nds")
                continue;
            const std::string path = std::string(folder) + name;
            if (is_running_rom(path.c_str()) && nitroFSInit(path.c_str())) {
                ::closedir(dir);
                std::printf("NitroFS: %s\n", path.c_str());
                return true;
            }
        }
        ::closedir(dir);
    }
    return false;
}
#endif

void ensure_directory_exists(const std::filesystem::path &dir) noexcept {
    std::error_code ec;
    if (regml::fs::is_directory(dir, ec)) {
        return;
    }
    ec.clear();
    regml::fs::create_directories(dir, ec);
    if (regml::fs::is_directory(dir, ec)) {
        return;
    }
    const auto parent = dir.parent_path();
    if (!parent.empty()) {
        ::mkdir(parent.string().c_str(), 0777);
    }
    if (::mkdir(dir.string().c_str(), 0777) != 0 && errno != EEXIST) {
        std::printf("Warning: failed to create %s (errno=%d)\n", dir.string().c_str(), errno);
        std::fflush(stdout);
    }
}

} // namespace

#if REGML_BLOCKSDS
namespace {
int regml_main(int argc, char **argv);
struct MainArgs {
    int argc;
    char **argv;
};
int regml_main_thread(void *arg) {
    auto *args = static_cast<MainArgs *>(arg);
    return regml_main(args->argc, args->argv);
}
} // namespace

// BlocksDS runs main() on a ~16 KB stack in DTCM (__stacksize__ is a devkitARM-only knob), which the
// loader, the VM and C++ exception unwinding overflow on hardware ("data abort"). Run the real main
// on a cothread with a large stack in main RAM instead. The frame step runs on the DTCM stack and
// only spills deep script calls here: a run to Undertale's first battle used under 12 KB of it, so
// 128 KB leaves a wide margin; the 384 KB the old 512 KB stack took went missing from the heap,
// and the first battle ran out of memory.
static int run_main_thread(int argc, char **argv) {
    static MainArgs args{argc, argv};
    constexpr std::size_t kStack = 128 * 1024;
    cothread_t thread = cothread_create(regml_main_thread, &args, kStack, 0);
    if (thread < 0) {
        consoleDemoInit();
        std::printf("reGML: cannot allocate %u KB stack\n", static_cast<unsigned>(kStack / 1024));
        wait_for_key_press();
        return 1;
    }
    while (!cothread_has_joined(thread)) {
        cothread_yield_irq(IRQ_VBLANK);
    }
    const int result = cothread_get_exit_code(thread);
    cothread_delete(thread);
    return result;
}

// main() itself only waits for the game cothread. It moves to a small main RAM stack so the DTCM
// user stack area is free for the frame step (see fast_stack.cpp).
namespace {
struct MainCall {
    int argc;
    char **argv;
    int result;
};
alignas(8) unsigned char main_thread_stack[16 * 1024];
} // namespace

int main(int argc, char **argv) {
    // The heap may grow up to the start of DTCM, right below the frame-step stack. Keep 32 KB
    // between them so a deep call that overflows DTCM lands in unused RAM, not in heap blocks.
    (void)reduceHeapSize(32 * 1024);
    MainCall call{argc, argv, 0};
    regml::dsi_fast_stack_claim(
        [](void *data) {
            auto &main_call = *static_cast<MainCall *>(data);
            main_call.result = run_main_thread(main_call.argc, main_call.argv);
        },
        &call, main_thread_stack + sizeof main_thread_stack);
    return call.result;
}

namespace {
int regml_main(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
#if REGML_BLOCKSDS
    regml::dsi_install_crash_handler();
#else
    defaultExceptionHandler();
#endif
    if (isDSiMode()) {
        setCpuClock(true);
    }
    consoleDemoInit();
    std::printf("reGML %.*s DSi (v38: Hotland y Waterfall aun mas rapidos)\n", static_cast<int>(regml::version.size()),
                regml::version.data());
    std::printf("Mode: %s (%s)\n",
                isDSiMode() ? "DSi (TWL 16MB)" : "DS (NTR 4MB)",
                (REG_SCFG_CLK & 1) ? "134MHz" : "67MHz");
    std::fflush(stdout);
    try {
        regml::dsi_gpu_begin();
        std::printf("GPU initialized\n");
        std::fflush(stdout);

        std::printf("Mounting FAT...\n");
        std::fflush(stdout);
        if (!fatInitDefault() && !mount_twl_sd_fallback()) {
#if REGML_BLOCKSDS
            std::printf("fatInitDefault() failed\n");
            std::fflush(stdout);
            wait_for_key_press();
            return 1;
#else
            const bool sd_init = blkDevInit(BlkDevice_TwlSdCard);
            const bool sd_pres = blkDevIsPresent(BlkDevice_TwlSdCard);
            const std::uint32_t sd_secs = blkDevGetSectorCount(BlkDevice_TwlSdCard);
            std::printf("fatInitDefault() failed\n");
            std::printf("TwlSd init=%d pres=%d secs=%lu\n",
                        sd_init ? 1 : 0, sd_pres ? 1 : 0, static_cast<unsigned long>(sd_secs));
            std::fflush(stdout);
            wait_for_key_press();
            return 1;
#endif
        }
        std::printf("FAT mounted\n");
        std::fflush(stdout);

        // The game and its packs come from inside this .nds (nitro:/reGML/, made by
        // `regml build-nds`) when it carries them, otherwise from the SD card as before.
        bool nitro_mounted = false;
#if REGML_BLOCKSDS
        nitro_mounted = mount_nitrofs();
        std::printf(nitro_mounted ? "NitroFS montado\n" : "Sin NitroFS: se lee la SD\n");
#endif
        std::filesystem::path package = "/reGML/data.win";
        if (argc > 1 && argv[1] && argv[1][0] != '\0') {
            package = argv[1];
        } else if (nitro_mounted && path_exists("nitro:/reGML/data.win")) {
            package = "nitro:/reGML/data.win";
        } else if (path_exists("sd:/reGML/data.win")) {
            package = "sd:/reGML/data.win";
        }

        std::printf("Package: %s\n", package.string().c_str());
        std::fflush(stdout);
        const bool package_in_rom = package.string().rfind("nitro:", 0) == 0;

        regml::PlayOptions options;
        const std::string pkg_str = package.string();
        if (pkg_str.rfind("sd:", 0) == 0 || package_in_rom || path_exists("sd:/")) {
            options.save_directory = "sd:/reGML/saves";
        } else {
            options.save_directory = "/reGML/saves";
        }
        ensure_directory_exists(options.save_directory);
        options.speed_controls = true;
        // Settings files (speed, debug overlay, profiler...) and their logs live on the SD card:
        // the .nds is read-only.
        const auto game_directory = package_in_rom ? std::filesystem::path("sd:/reGML") : package.parent_path();
        if (path_exists(game_directory / "regml-speed.txt")) {
            std::ifstream sf(game_directory / "regml-speed.txt");
            std::string raw;
            if (sf >> raw) {
                if (!raw.empty() && (raw.back() == 'x' || raw.back() == 'X')) {
                    raw.pop_back();
                }
                const double val = std::strtod(raw.c_str(), nullptr);
                if (val >= 0.01 && val <= 1000.0) {
                    options.speed_multiplier = val;
                    std::printf("Speed: %.2fx\n", val);
                    std::fflush(stdout);
                }
            }
        }
        options.debug_overlay = path_exists(game_directory / regml::debug_overlay_marker);
        if (path_exists(game_directory / "regml-input.txt")) {
            options.input_script = game_directory / "regml-input.txt";
        }
        if (path_exists(game_directory / "regml-trace.enabled")) {
            options.trace_log = game_directory / "regml-trace.log";
        }
        if (path_exists(game_directory / "regml-profile.enabled")) {
            options.profile_log = game_directory / "regml-profile.csv";
        }

#if REGML_BLOCKSDS
        // Sampling profiler, only with regml-pcprof.enabled next to data.win: its histogram takes
        // about 230 KB of heap, which battles need.
        if (path_exists(game_directory / "regml-pcprof.enabled")) {
            regml::g_dsi_profile_path = (game_directory / "regml-pcprof.bin").string();
            regml::dsi_profiler_start();
        }
#endif
        std::printf("Starting play_game...\n");
        std::fflush(stdout);
        const auto report = regml::play_game(package, options);
        std::cout << "reGML " << regml::version << " DSi\nFrames: " << report.frames
                  << "\nVM instructions: " << report.instructions << "\nRoom: " << report.room << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::printf("reGML DSi error: %s\n", error.what());
        std::fflush(stdout);
        wait_for_key_press();
        return 1;
    } catch (...) {
        std::printf("reGML DSi error: unknown exception\n");
        std::fflush(stdout);
        wait_for_key_press();
        return 1;
    }
}
#if REGML_BLOCKSDS
} // namespace
#endif
