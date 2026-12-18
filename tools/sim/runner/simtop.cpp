extern "C" int regml_sim_no_batch;
// Simulator top screen: replays the polygons gpu.cpp sends to the DS 3D engine into a 256x192
// image, sampling textures without filtering like the hardware.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include <algorithm>

namespace {
struct Vtx { float x, y; int s, t; };
struct Poly { unsigned tex; int n; Vtx v[4]; int r, g, b; int alpha; };
std::vector<Poly> g_polys;
int g_bound = 0, g_mode = 0, g_r = 31, g_g = 31, g_b = 31, g_s = 0, g_t = 0;
unsigned g_fmt = 0x1F0000u;
int g_clear_r = 2, g_clear_g = 2, g_clear_b = 6;
Poly g_cur{};
int g_cur_n = 0;

bool want_frame(unsigned f) {
    static std::vector<std::pair<std::pair<unsigned, unsigned>, unsigned>> ranges;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (FILE *nb = std::fopen("nobatch.txt", "rb")) { regml_sim_no_batch = 1; std::fclose(nb); }
        char buf[512] = {0};
        if (FILE *f = std::fopen("simtop.txt", "rb")) { std::fread(buf, 1, sizeof buf - 1, f); std::fclose(f); }
        if (buf[0]) {
            std::string s = buf;
            while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
            std::size_t p = 0;
            while (p < s.size()) {
                std::size_t q = s.find(',', p);
                if (q == std::string::npos) q = s.size();
                std::string item = s.substr(p, q - p);
                unsigned a = 0, b = 0, st = 1;
                if (std::sscanf(item.c_str(), "%u-%u:%u", &a, &b, &st) >= 2) {
                } else { a = b = std::strtoul(item.c_str(), nullptr, 10); }
                ranges.push_back({{a, b}, st ? st : 1});
                p = q + 1;
            }
        }
    }
    for (auto &r : ranges)
        if (f >= r.first.first && f <= r.first.second && (f - r.first.first) % r.second == 0) return true;
    return false;
}

inline int ex6(int c5) { return c5 ? c5 * 2 + 1 : 0; }

void raster_poly(std::vector<std::uint16_t> &fb, const Poly &p) {
    const Vtx &a = p.v[0], &b = p.v[1], &c = p.v[2];
    float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (area == 0.0f && p.n == 4) {
        // degenerate first triangle: nothing to interpolate from
        return;
    }
    if (area == 0.0f) return;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (int i = 0; i < p.n; ++i) {
        minx = std::min(minx, p.v[i].x); maxx = std::max(maxx, p.v[i].x);
        miny = std::min(miny, p.v[i].y); maxy = std::max(maxy, p.v[i].y);
    }
    const int x0 = std::max(0, (int)std::floor(minx));
    const int x1 = std::min(255, (int)std::ceil(maxx));
    const int y0 = std::max(0, (int)std::floor(miny));
    const int y1 = std::min(191, (int)std::ceil(maxy));
    // texture as the hardware sees it: TEXIMAGE_PARAM -> VRAM (A, B, C, D are contiguous in LCDC space)
    const std::uint16_t *tex = nullptr;
    int tw = 0, th = 0;
    if (((p.tex >> 26) & 7u) != 0) {
        tex = reinterpret_cast<const std::uint16_t *>(0x06800000u + (p.tex & 0xFFFFu) * 8u);
        tw = 8 << ((p.tex >> 20) & 7u);
        th = 8 << ((p.tex >> 23) & 7u);
    }
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            bool inside = true;
            for (int i = 0; i < p.n && inside; ++i) {
                const Vtx &e0 = p.v[i], &e1 = p.v[(i + 1) % p.n];
                float w = (e1.x - e0.x) * (py - e0.y) - (e1.y - e0.y) * (px - e0.x);
                if (area < 0) w = -w;
                if (w < 0) inside = false;
            }
            if (!inside) continue;
            int r = ex6(p.r), g = ex6(p.g), bl = ex6(p.b), al = p.alpha;
            if (tex) {
                // the DS interpolates texture coordinates at the pixel corner
                const float qx = (float)x, qy = (float)y;
                float u0 = (b.x - qx) * (c.y - qy) - (c.x - qx) * (b.y - qy);
                float u1 = (c.x - qx) * (a.y - qy) - (a.x - qx) * (c.y - qy);
                float u2 = (a.x - qx) * (b.y - qy) - (b.x - qx) * (a.y - qy);
                const float sum = u0 + u1 + u2;
                u0 /= sum; u1 /= sum; u2 /= sum;
                const float s = u0 * a.s + u1 * b.s + u2 * c.s;
                const float t = u0 * a.t + u1 * b.t + u2 * c.t;
                int tx = (int)std::floor(s / 16.0f), ty = (int)std::floor(t / 16.0f);
                tx = std::clamp(tx, 0, tw - 1);
                ty = std::clamp(ty, 0, th - 1);
                const std::uint16_t texel = tex[(std::size_t)ty * tw + tx];
                if (!(texel & 0x8000u)) continue;
                const int tr = ex6(texel & 31), tg = ex6((texel >> 5) & 31), tb = ex6((texel >> 10) & 31);
                r = ((tr + 1) * (r + 1) - 1) / 64;
                g = ((tg + 1) * (g + 1) - 1) / 64;
                bl = ((tb + 1) * (bl + 1) - 1) / 64;
            }
            std::uint16_t &d = fb[(std::size_t)y * 256 + x];
            int r5 = r >> 1, g5 = g >> 1, b5 = bl >> 1;
            if (al < 31) {
                const int dr = d & 31, dg = (d >> 5) & 31, db = (d >> 10) & 31;
                r5 = (r5 * (al + 1) + dr * (31 - al)) / 32;
                g5 = (g5 * (al + 1) + dg * (31 - al)) / 32;
                b5 = (b5 * (al + 1) + db * (31 - al)) / 32;
            }
            d = (std::uint16_t)(r5 | (g5 << 5) | (b5 << 10));
        }
    }
}
} // namespace

extern "C" void st_begin(int mode) { g_mode = mode; g_cur_n = 0; }
extern "C" void st_texcoord(int s, int t) { g_s = (std::int16_t)s; g_t = (std::int16_t)t; }
extern "C" void st_color(int r, int g, int b) { g_r = r >> 3; g_g = g >> 3; g_b = b >> 3; }
extern "C" void st_polyfmt(unsigned fmt) { g_fmt = fmt; }
extern "C" void st_bind(int id) { g_bound = id; }
extern "C" void st_clear(int r, int g, int b) { g_clear_r = r; g_clear_g = g; g_clear_b = b; }
extern "C" void st_teximage(int w, int h, const void *data) {
    (void)w; (void)h; (void)data;
}
extern "C" void st_vertex(int x, int y, int vw, int vh) {
    Vtx v;
    // vertex units are 1/32 pixel of the viewport; the DS snaps to whole screen pixels
    v.x = std::floor((float)(std::int16_t)x * 256.0f / (32.0f * vw));
    v.y = std::floor((float)(std::int16_t)y * 192.0f / (32.0f * vh));
    v.s = g_s;
    v.t = g_t;
    if (g_cur_n == 0) {
        g_cur.tex = g_bound > 0 ? *reinterpret_cast<volatile std::uint32_t *>(0x040004A8u) : 0u;
        g_cur.r = g_r; g_cur.g = g_g; g_cur.b = g_b;
        g_cur.alpha = (int)((g_fmt >> 16) & 31u);
    }
    g_cur.v[g_cur_n++] = v;
    const int need = (g_mode == 0) ? 3 : 4;
    if (g_cur_n == need) {
        g_cur.n = need;
        g_polys.push_back(g_cur);
        g_cur_n = 0;
    }
}

void simtop_reset() { g_polys.clear(); }

void simtop_dump(unsigned frame) {
    if (!want_frame(frame)) { g_polys.clear(); return; }
    std::vector<std::uint16_t> fb(256 * 192, (std::uint16_t)(g_clear_r | (g_clear_g << 5) | (g_clear_b << 10)));
    for (const Poly &p : g_polys) {
        raster_poly(fb, p);
    }
    char name[64];
    std::snprintf(name, sizeof name, "top_%05u.ppm", frame);
    if (FILE *f = std::fopen(name, "wb")) {
        std::fprintf(f, "P6\n256 192\n255\n");
        for (std::uint16_t c : fb) {
            unsigned char px[3] = {(unsigned char)((c & 31) * 255 / 31), (unsigned char)(((c >> 5) & 31) * 255 / 31),
                                   (unsigned char)(((c >> 10) & 31) * 255 / 31)};
            std::fwrite(px, 1, 3, f);
        }
        std::fclose(f);
    }
    g_polys.clear();
}

extern "C" { int regml_sim_no_batch = 0; }
