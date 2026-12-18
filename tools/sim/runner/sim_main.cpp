#include <sys/time.h>
#include <cstdint>
#include <cmath>
#include <cstring>
extern "C" {
int T_dcmpeq(double, double); int T_dcmplt(double, double); int T_dcmple(double, double); int T_dcmpge(double, double); int T_dcmpgt(double, double);
int T_eqdf2(double, double); int T_nedf2(double, double); int T_cmpdf2(double, double); int T_ltdf2(double, double); int T_ledf2(double, double); int T_gedf2(double, double); int T_gtdf2(double, double);
int L_dcmpeq(double, double); int L_dcmplt(double, double); int L_dcmple(double, double); int L_dcmpge(double, double); int L_dcmpgt(double, double);
int L__eqdf2(double, double); int L__nedf2(double, double); int L__cmpdf2(double, double); int L__ltdf2(double, double); int L__ledf2(double, double); int L__gedf2(double, double); int L__gtdf2(double, double);
unsigned flagsT_le(double, double); unsigned flagsT_rle(double, double); unsigned flagsL_le(double, double); unsigned flagsL_rle(double, double);
}
#include <random>
#include <bit>
namespace canon {
template <typename Engine> double canonical_double(Engine &engine) {
#if REGML_DSI
    static_assert(Engine::min() == 0 && Engine::max() == 0xffffffffu);
    const std::uint64_t low = static_cast<std::uint32_t>(engine());
    const std::uint64_t value = low | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(engine())) << 32);
    if (value == 0)
        return 0.0;
    const int shift = std::countl_zero(value);
    const std::uint64_t normal = value << shift; // top bit set
    std::uint64_t mantissa = normal >> 11;       // 53 bits
    const unsigned rest = static_cast<unsigned>(normal & 0x7ffu);
    if (rest > 0x400u || (rest == 0x400u && (mantissa & 1u)))
        ++mantissa;
    int exponent = 1022 - shift; // value / 2^64 = mantissa / 2^52 * 2^(-1 - shift)
    if (mantissa >> 53) {
        mantissa >>= 1;
        ++exponent;
    }
    if (exponent >= 1023)
        return std::nextafter(1.0, 0.0);
    return std::bit_cast<double>((static_cast<std::uint64_t>(exponent) << 52) |
                                 (mantissa & ((std::uint64_t{1} << 52) - 1)));
#else
    return std::generate_canonical<double, 53>(engine);
#endif
}
}
extern "C" std::uint64_t __math_u64_mulhi_u64(std::uint64_t, std::uint64_t);
extern "C" std::int64_t __math_s64_mulhi_s64(std::int64_t, std::int64_t);
#include <vector>
#include "game.hpp"
#include "platform/dsi/fast_stack.hpp"
#ifdef SIMSND
#include "audio/dsi/output.hpp"
#include "audio/sdl/audio.hpp"
#include <cstdint>
static std::uint64_t g_sim_ticks = 0;
extern "C" std::uint64_t sim_now_ticks(void) { return g_sim_ticks; }
extern "C" unsigned sim_sound_stats(unsigned *k, unsigned *v, unsigned *f);
static void sim_set_timer() {
    *(volatile std::uint16_t *)0x04000108 = (std::uint16_t)g_sim_ticks;
    *(volatile std::uint16_t *)0x0400010C = (std::uint16_t)(g_sim_ticks >> 16);
}
#endif
#ifdef SIMGL
#include "platform/dsi/subtext.hpp"
#include <cstdio>
static void sim_dump_sub(unsigned frame) {
    static unsigned last_hash = 0;
    const auto *vram = reinterpret_cast<const unsigned char *>(0x06200000 + 4 * 0x4000);
    unsigned h = 2166136261u;
    for (int i = 0; i < 256 * 128 * 2; ++i) h = (h ^ vram[i]) * 16777619u;
    if (h == last_hash) return;
    last_hash = h;
    char name[64];
    std::snprintf(name, sizeof name, "sub_%05u.raw", frame);
    if (FILE *f = std::fopen(name, "wb")) {
        std::fwrite(vram, 1, 256 * 128 * 2, f);
        std::fclose(f);
    }
}
#endif
#ifdef SIMTOP
void simtop_reset();
void simtop_dump(unsigned frame);
#endif
namespace regml { std::uint32_t dsi_free_heap_bytes(); void dsi_memory_guard_install(); }
#if REGML_LAZY_STRINGS
#define SIM_STRING_BYTES regml::g_lazy_string_bytes
#else
#define SIM_STRING_BYTES 0
#endif
#ifdef SIMGL
#include "platform/dsi/gpu.hpp"
namespace regml { std::uint32_t dsi_free_heap_bytes(); }
static unsigned g_every = 0;
static bool getenv_frames(std::size_t f) { if (!g_every) { const char *e = std::getenv("SIMEVERY"); g_every = e ? std::strtoul(e, nullptr, 10) : 1000000; } return f % g_every == 0; }
#endif
#include <stdexcept>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
extern "C" __attribute__((noinline)) void sim_frame_marker(unsigned frame) { __asm__ volatile("" ::"r"(frame) : "memory"); }
static int deep_throw(int n) { if (n == 0) throw std::runtime_error("deep"); return deep_throw(n - 1) + 1; }
static int sim_main_body(int argc, char **argv) {
    if (argc > 5 && std::string(argv[5]) == "dcmptest") {
        std::uint32_t x = 2463534242u;
        auto rnd = [&]() { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
        const std::uint64_t specials[] = {0, 0x8000000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
            0x7ff8000000000000ull, 0xfff8000000000000ull, 0x7ff0000000000001ull, 0x7ff4000000000000ull, 0xffffffffffffffffull,
            0x0000000000000001ull, 0x8000000000000001ull, 0x000fffffffffffffull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
            0x3ff0000000000001ull, 0x7fefffffffffffffull, 0xffefffffffffffffull, 0x4000000000000000ull, 0x0010000000000000ull};
        const int ns = sizeof specials / sizeof specials[0];
        auto pick = [&](std::uint64_t other) -> std::uint64_t {
            std::uint32_t v = rnd();
            switch (v % 6) {
            case 0: return specials[rnd() % ns];
            case 1: return other;
            case 2: return other ^ (std::uint64_t(1) << (rnd() % 64));
            case 3: return other + (rnd() % 3) - 1;
            default: return (std::uint64_t(rnd()) << 32) | rnd();
            }
        };
        long bad = 0, n = 0;
        std::uint64_t prev = 0x3ff0000000000000ull;
        for (long i = 0; i < 400000; ++i) {
            std::uint64_t ab = pick(prev), bb = pick(ab); prev = bb;
            if (i < ns * ns) { ab = specials[i / ns]; bb = specials[i % ns]; }
            double a, b; std::memcpy(&a, &ab, 8); std::memcpy(&b, &bb, 8);
            int r[24] = {T_dcmpeq(a, b), L_dcmpeq(a, b), T_dcmplt(a, b), L_dcmplt(a, b), T_dcmple(a, b), L_dcmple(a, b),
                T_dcmpge(a, b), L_dcmpge(a, b), T_dcmpgt(a, b), L_dcmpgt(a, b), T_eqdf2(a, b) != 0, L__eqdf2(a, b) != 0,
                T_nedf2(a, b) != 0, L__nedf2(a, b) != 0, T_cmpdf2(a, b), L__cmpdf2(a, b), T_ltdf2(a, b), L__ltdf2(a, b),
                T_ledf2(a, b), L__ledf2(a, b), T_gedf2(a, b), L__gedf2(a, b), T_gtdf2(a, b), L__gtdf2(a, b)};
            ++n;
            bool ok = true;
            for (int k = 0; k < 24; k += 2) if (r[k] != r[k + 1]) ok = false;
            // ltdf2 etc. only promise the sign
            if ((int)flagsT_le(a, b) != (int)flagsL_le(a, b) || (int)flagsT_rle(a, b) != (int)flagsL_rle(a, b)) ok = false;
            if (!ok) { if (bad < 10) { std::printf("bad %016llx %016llx:", (unsigned long long)ab, (unsigned long long)bb); for (int k = 0; k < 24; ++k) std::printf(" %d", r[k]); std::printf(" f %x %x %x %x\n", flagsT_le(a, b), flagsL_le(a, b), flagsT_rle(a, b), flagsL_rle(a, b)); } ++bad; }
        }
        std::printf("dcmptest n=%ld bad=%ld\n", n, bad);
        return 0;
    }
    if (argc > 5 && std::string(argv[5]) == "canontest") {
        struct Fake { using result_type = std::uint32_t; static constexpr result_type min() { return 0; } static constexpr result_type max() { return 0xffffffffu; }
            std::uint32_t v[2]; int i = 0; result_type operator()() { return v[(i++) & 1]; } };
        std::mt19937 a{12345}, b{12345};
        long bad = 0;
        for (long k = 0; k < 300000; ++k) {
            double x = canon::canonical_double(a), y = std::generate_canonical<double, 53>(b);
            if (std::bit_cast<std::uint64_t>(x) != std::bit_cast<std::uint64_t>(y)) ++bad;
        }
        std::uint32_t r = 99;
        auto rnd = [&]() { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
        const std::uint32_t sp[] = {0, 1, 0x7ff, 0x800, 0x801, 0xfff, 0x400, 0x3ff, 0xfffff800u, 0xfffffc00u, 0xfffffbffu, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0x00100000u};
        for (long k = 0; k < 300000; ++k) {
            Fake f1, f2;
            const int n = sizeof sp / sizeof sp[0];
            f1.v[0] = (k % 3 == 0) ? sp[rnd() % n] : rnd(); f1.v[1] = (k % 5 < 2) ? sp[rnd() % n] : (k % 7 == 0 ? 0u : rnd());
            f2 = f1;
            double x = canon::canonical_double(f1), y = std::generate_canonical<double, 53>(f2);
            if (std::bit_cast<std::uint64_t>(x) != std::bit_cast<std::uint64_t>(y)) { if (bad < 5) std::printf("bad %08x %08x %a %a\n", f1.v[0], f1.v[1], x, y); ++bad; }
        }
        std::printf("canontest bad=%ld\n", bad);
        return 0;
    }
    if (argc > 5 && std::string(argv[5]) == "multest") {
        // reference products from 16-bit pieces (no 64-bit multiply anywhere)
        auto mul32 = [](std::uint32_t a, std::uint32_t b, std::uint32_t &lo, std::uint32_t &hi) {
            std::uint32_t al = a & 0xffff, ah = a >> 16, bl = b & 0xffff, bh = b >> 16;
            std::uint32_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
            std::uint32_t mid = (ll >> 16) + (lh & 0xffff) + (hl & 0xffff);
            lo = (ll & 0xffff) | (mid << 16);
            hi = hh + (lh >> 16) + (hl >> 16) + (mid >> 16);
        };
        auto ref128 = [&](std::uint32_t a0, std::uint32_t a1, std::uint32_t b0, std::uint32_t b1, std::uint32_t w[4]) {
            std::uint32_t acc[5] = {0, 0, 0, 0, 0};
            std::uint32_t av[2] = {a0, a1}, bv[2] = {b0, b1};
            for (int i = 0; i < 2; ++i) for (int j = 0; j < 2; ++j) {
                std::uint32_t lo, hi; mul32(av[i], bv[j], lo, hi);
                int k = i + j; std::uint32_t c;
                std::uint32_t old = acc[k]; acc[k] += lo; c = acc[k] < old;
                old = acc[k + 1]; acc[k + 1] += hi + c; c = (acc[k + 1] < old) || (c && acc[k + 1] == old);
                for (int m = k + 2; c && m < 5; ++m) { acc[m] += 1; c = acc[m] == 0; }
            }
            for (int i = 0; i < 4; ++i) w[i] = acc[i];
        };
        std::uint32_t x = 2463534242u; long bad = 0, n = 0;
        auto rnd = [&]() { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
        auto pick = [&]() -> std::uint32_t { std::uint32_t v = rnd(); switch (v & 7) { case 0: return 0; case 1: return 0xffffffffu; case 2: return v >> 20; case 3: return 0x80000000u; default: return rnd(); } };
        for (long i = 0; i < 300000; ++i, ++n) {
            std::uint32_t a0 = pick(), a1 = pick(), b0 = pick(), b1 = pick(), w[4];
            ref128(a0, a1, b0, b1, w);
            volatile std::uint64_t a = (std::uint64_t(a1) << 32) | a0, b = (std::uint64_t(b1) << 32) | b0;
            std::uint64_t lo = a * b, hi = __math_u64_mulhi_u64(a, b);
            if (lo != ((std::uint64_t(w[1]) << 32) | w[0]) || hi != ((std::uint64_t(w[3]) << 32) | w[2])) ++bad;
            std::uint64_t shi = static_cast<std::uint64_t>(__math_s64_mulhi_s64(static_cast<std::int64_t>(a), static_cast<std::int64_t>(b)));
            std::uint64_t exp = ((std::uint64_t(w[3]) << 32) | w[2]);
            if (a1 >> 31) exp -= b;
            if (b1 >> 31) exp -= a;
            if (shi != exp) ++bad;
        }
        double sq = 0, at = 0;
        for (int i = 1; i < 2000; ++i) { sq += std::sqrt(double(i) * 1.37); at += std::atan2(double(i % 37) - 18.5, double(i % 53) - 26.1); }
        std::uint64_t sb, ab; std::memcpy(&sb, &sq, 8); std::memcpy(&ab, &at, 8);
        std::printf("multest n=%ld bad=%ld sq=%016llx at=%016llx\n", n, bad, (unsigned long long)sb, (unsigned long long)ab);
        return 0;
    }
    if (argc > 5 && std::string(argv[5]) == "stacktest") {
        // exception through the DTCM switch and through a spill
        struct T { int r; } t{0};
        try {
            regml::dsi_fast_stack_run([](void *p) {
                volatile char pad[9500]; pad[0] = 1; (void)pad;
                std::printf("low=%d\n", (int)regml::dsi_fast_stack_low());
                regml::dsi_fast_stack_spill([](void *) { deep_throw(50); }, nullptr);
            }, &t);
        } catch (const std::exception &e) { std::printf("caught %s\n", e.what()); }
        try { regml::dsi_fast_stack_run([](void *) { deep_throw(10); }, nullptr); }
        catch (const std::exception &e) { std::printf("caught2 %s\n", e.what()); }
        std::printf("low after=%d\n", (int)regml::dsi_fast_stack_low());
        return 0;
    }
    if (argc < 4) { std::printf("usage: sim data.win frames savedir [input]\n"); return 2; }
    const unsigned frames = std::strtoul(argv[2], nullptr, 10);
    std::map<std::size_t, regml::KeyboardState> replay;
    if (argc > 4) {
        std::ifstream f(argv[4]);
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream row(line);
            std::size_t frame; row >> frame;
            regml::KeyboardState k{};
            int key;
            while (row >> key) k[static_cast<std::size_t>(key)] = true;
            replay[frame] = k;
        }
    }
    try {
        const char *sim_room = argc > 8 && std::string(argv[8]) != "-" ? argv[8] : nullptr;
        regml::GameSession session(argv[1], 1u, argv[3], {}, sim_room ? std::string_view(sim_room) : std::string_view{});
        session.canvas().gpu_target(true);
        if (argc > 6) { // eat N KB of heap, as a hardware build with less free RAM
            const std::size_t kb = std::strtoul(argv[6], nullptr, 10);
            // in 64 KB pieces, so a fragmented heap does not make the test fail by itself
            std::size_t got = 0;
            while (got + 64 <= kb) {
                volatile char *piece = static_cast<char *>(std::malloc(64 * 1024));
                if (!piece) break;
                for (std::size_t i = 0; i < 64 * 1024; i += 256) piece[i] = 1;
                got += 64;
            }
            std::printf("eaten %u KB: %s (%u KB) s=%uK\n", (unsigned)kb, got + 64 > kb ? "ok" : "FAIL", (unsigned)got, (unsigned)(SIM_STRING_BYTES / 1024));
        }
        regml::dsi_memory_guard_install();
#ifdef SIMSND
        regml::DsiAudioOutput sound_out(session, 1.0);
#endif
        regml::KeyboardState keys{}, pressed{};
        std::string room;
#ifdef SIMGL
        regml::dsi_subtext_init(".");
#endif
        for (unsigned i = 0; i < frames; ++i) {
            const auto prev = keys;
            if (auto it = replay.find(session.frames()); it != replay.end()) keys = it->second;
            for (std::size_t k = 0; k < keys.size(); ++k) pressed[k] = keys[k] && !prev[k];
            sim_frame_marker(i);
            if (argc > 9 && i == std::strtoul(argv[9], nullptr, 10)) {
                std::map<std::string, int> hist;
                for (const auto &st : session.instance_states()) ++hist[st.object_name];
                for (const auto &[n, c] : hist) std::printf("INST %4d %s\n", c, n.c_str());
            }
            if (argc > 7) {
                static unsigned wlo = std::strtoul(argv[7], nullptr, 10), whi = std::strtoul(std::strchr(argv[7], ':') + 1, nullptr, 10);
                if (i >= wlo && i < whi)
                    std::printf("W %u room=%s free=%uK\n", i, session.room_name().c_str(),
                                (unsigned)(regml::dsi_free_heap_bytes() / 1024));
            }
            struct TickCall { regml::GameSession &s; decltype(keys) &k; decltype(pressed) &p; } call{session, keys, pressed};
#ifdef SIMGL
            regml::dsi_gpu_begin();
#ifdef SIMTOP
            simtop_reset();
#endif
            regml::dsi_subtext_frame_begin();
#endif
            regml::dsi_fast_stack_run([](void *d) { auto &c = *static_cast<TickCall *>(d); c.s.tick(c.k, c.p); }, &call);
#ifdef SIMSND
            g_sim_ticks += 1092; // 33.4 ms per frame
            sim_set_timer();
            sound_out.pump();
            if (session.frames() % 300 == 0) {
                unsigned k, v, f; unsigned p = sim_sound_stats(&k, &v, &f);
                std::printf("SND F%u plays=%u kills=%u vol=%u freq=%u\n", (unsigned)session.frames(), p, k, v, f);
            }
#endif
#ifdef SIMGL
            regml::dsi_subtext_present();
            if (session.frames() % 20 == 0) sim_dump_sub((unsigned)session.frames());
#ifdef SIMTOP
            simtop_dump((unsigned)session.frames());
#endif
            regml::dsi_gpu_presented();
            if (session.frames() % 300 == 0 || getenv_frames(session.frames())) {
                {
                    static long long last_us = 0;
                    timeval tv{}; gettimeofday(&tv, nullptr);
                    const long long now_us = tv.tv_sec * 1000000LL + tv.tv_usec;
#ifdef SIMSND
                    std::vector<regml::GameAudio::DsiVoiceInfo> vv; session.dsi_audio().dsi_voices(vv);
                    const unsigned nv = (unsigned)vv.size();
#else
                    const unsigned nv = 0;
#endif
                    std::printf("M F%u inst=%u voices=%u ms/frame=%.2f\n", (unsigned)session.frames(),
                                0u, nv, last_us ? (now_us - last_us) / 300000.0 : 0.0);
                    last_us = now_us;
                }
                std::printf("F%u u=%u r=%u h=%u free=%uK x=%u s=%uK\n", (unsigned)session.frames(), (unsigned)regml::g_dsi_stat_uploads,
                            (unsigned)regml::g_dsi_stat_disk_reads, (unsigned)regml::g_dsi_stat_ram_hits, (unsigned)(regml::dsi_free_heap_bytes() / 1024),
                            (unsigned)regml::g_dsi_stat_upload_fails, (unsigned)(SIM_STRING_BYTES / 1024));
                regml::g_dsi_stat_uploads = regml::g_dsi_stat_disk_reads = regml::g_dsi_stat_ram_hits = regml::g_dsi_stat_upload_fails = 0;
            }
#endif
            if (session.room_name() != room) {
                room = session.room_name();
                std::printf("frame %u room %s instr %u\n", i, room.c_str(), (unsigned)session.instructions());
            }
        }
        std::printf("frames=%u instr=%u room=%s\n", (unsigned)session.frames(), (unsigned)session.instructions(), room.c_str());
    } catch (const std::exception &e) {
        std::printf("error: %s\n", e.what());
        return 1;
    }
    return 0;
}

extern "C" char __sp_usr[];
extern "C" void regml_dsi_call_on_stack(void *stack_top, void (*function)(void *), void *argument);
alignas(8) static unsigned char sim_main_stack[64 * 1024];
struct SimMain { int argc; char **argv; int result; };
int main(int argc, char **argv) {
    // Like the DSi: start on the DTCM user stack, then main() claims it and moves away.
    SimMain m{argc, argv, 0};
    for (auto &b : sim_main_stack) b = 0xA5;
    regml_dsi_call_on_stack(__sp_usr, [](void *d) {
        regml::dsi_fast_stack_claim([](void *d2) {
            auto &mm = *static_cast<SimMain *>(d2);
            mm.result = sim_main_body(mm.argc, mm.argv);
        }, d, sim_main_stack + sizeof sim_main_stack);
    }, &m);
    std::size_t untouched = 0;
    while (untouched < sizeof sim_main_stack && sim_main_stack[untouched] == 0xA5) ++untouched;
    std::printf("main stack used %u bytes\n", (unsigned)(sizeof sim_main_stack - untouched));
    return m.result;
}
