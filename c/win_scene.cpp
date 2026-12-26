/*
 * frame-blood static Wallpaper Engine scene renderer (M3.0).
 * Clean-room implementation from the format notes in docs/m3-scenes-research.md.
 * See win_scene.h for the exported API and coordinate/format notes.
 */
#include "win_scene.h"
#include "win_video.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr uint64_t kMaxFileBytes = 512ull * 1024 * 1024;
constexpr uint32_t kMaxDimension = 16384;
constexpr uint64_t kMaxPixels = 32ull * 1024 * 1024;
constexpr size_t kMaxJsonDepth = 64;
constexpr size_t kMaxDiag = 4000;

/* Parallax calibration (see win_scene.h; frame-blood's own, not WE pixel parity). */
constexpr double kParallaxAmplitudeUnits = 100.0;
constexpr double kMaxParallaxOffsetUnits = 200.0;
constexpr double kDefaultCameraParallaxAmount = 1.0;
constexpr double kDefaultCameraParallaxDelay = 0.0;
constexpr double kDefaultCameraParallaxMouseInfluence = 1.0;
constexpr double kMaxCameraParallaxScale = 4.0;
constexpr double kMaxCameraParallaxDelay = 5.0;
constexpr double kMaxParallaxDepth = 16.0;

struct Diag {
    std::string text;
    void add(const char *fmt, ...) {
        if (text.size() >= kMaxDiag) return;
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        if (!text.empty()) text += "; ";
        text += buf;
        if (text.size() > kMaxDiag) text.resize(kMaxDiag);
    }
};

static void fb_finish_diag(const Diag &d, char *diag, size_t diag_len) {
    if (!diag || diag_len == 0) return;
    size_t n = std::min(d.text.size(), diag_len - 1);
    if (n > 0) memcpy(diag, d.text.data(), n);
    diag[n] = '\0';
}

static inline uint32_t fb_rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---------------- filesystem helpers ---------------- */

static std::filesystem::path fb_u8path(const std::string &s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

static bool fb_path_is_file(const std::filesystem::path &p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) && !ec;
}

static bool fb_read_file(const std::string &path, std::vector<uint8_t> &out, uint64_t cap, std::string &err) {
    std::ifstream f(fb_u8path(path), std::ios::binary | std::ios::ate);
    if (!f) {
        err = "cannot open '" + path + "'";
        return false;
    }
    std::streamoff sz = f.tellg();
    if (sz < 0) {
        err = "cannot size '" + path + "'";
        return false;
    }
    if ((uint64_t)sz > cap) {
        err = "file too large: '" + path + "'";
        return false;
    }
    f.seekg(0);
    out.resize((size_t)sz);
    if (sz > 0 && !f.read(reinterpret_cast<char *>(out.data()), sz)) {
        err = "cannot read '" + path + "'";
        return false;
    }
    return true;
}

static std::string fb_join_path(const std::string &a, const std::string &b) {
    if (a.empty()) return b;
    if (a.back() == '/' || a.back() == '\\') return a + b;
    return a + "/" + b;
}

/* Normalizes a project-relative asset path: '\\' -> '/', drops "." and empty components,
 * rejects absolute paths, drive letters, colons and ".." components. */
static bool fb_normalize_rel(const std::string &in, std::string &out) {
    if (in.empty()) return false;
    if (in[0] == '/' || in[0] == '\\') return false;
    if (in.size() >= 2 && in[1] == ':') return false;
    std::string s = in;
    for (char &c : s)
        if (c == '\\') c = '/';
    out.clear();
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        std::string comp = s.substr(i, j - i);
        if (comp == "..") return false;
        for (char c : comp)
            if (c == ':' || c == '\0') return false;
        if (!comp.empty() && comp != ".") {
            if (!out.empty()) out.push_back('/');
            out += comp;
        }
        i = j + 1;
    }
    return !out.empty();
}

/* ---------------- minimal JSON parser ---------------- */

struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    const Json *get(const char *key) const {
        if (type != Obj) return nullptr;
        for (const auto &kv : o)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

struct JsonParser {
    const char *p = nullptr;
    const char *end = nullptr;
    size_t depth = 0;
    std::string err;

    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool fail(const char *m) {
        if (err.empty()) err = m;
        return false;
    }
    bool parse_value(Json &out) {
        ws();
        if (p >= end) return fail("unexpected end of json");
        if (++depth > kMaxJsonDepth) return fail("json nested too deeply");
        bool ok = false;
        char c = *p;
        if (c == '{') {
            ok = parse_obj(out);
        } else if (c == '[') {
            ok = parse_arr(out);
        } else if (c == '"') {
            out.type = Json::Str;
            ok = parse_str(out.s);
        } else if (c == 't' && end - p >= 4 && memcmp(p, "true", 4) == 0) {
            p += 4;
            out.type = Json::Bool;
            out.b = true;
            ok = true;
        } else if (c == 'f' && end - p >= 5 && memcmp(p, "false", 5) == 0) {
            p += 5;
            out.type = Json::Bool;
            out.b = false;
            ok = true;
        } else if (c == 'n' && end - p >= 4 && memcmp(p, "null", 4) == 0) {
            p += 4;
            out.type = Json::Null;
            ok = true;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            ok = parse_num(out);
        } else {
            return fail("unexpected character in json");
        }
        --depth;
        return ok;
    }
    bool parse_num(Json &out) {
        char *e = nullptr;
        double v = std::strtod(p, &e);
        if (e == p || e > end) return fail("bad number");
        p = e;
        out.type = Json::Num;
        out.n = v;
        return true;
    }
    bool parse_str(std::string &out) {
        ++p; /* opening quote */
        while (p < end) {
            unsigned char c = (unsigned char)*p++;
            if (c == '"') return true;
            if (c == '\\') {
                if (p >= end) return fail("unterminated escape");
                char e = *p++;
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (end - p < 4) return fail("bad unicode escape");
                    unsigned cp = 0;
                    for (int i = 0; i < 4; i++) {
                        char h = p[i];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                        else return fail("bad unicode escape");
                    }
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        unsigned lo = 0;
                        bool ok = true;
                        for (int i = 0; i < 4; i++) {
                            char h = p[2 + i];
                            lo <<= 4;
                            if (h >= '0' && h <= '9') lo |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') lo |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') lo |= (unsigned)(h - 'A' + 10);
                            else { ok = false; break; }
                        }
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    if (cp < 0x80) {
                        out.push_back((char)cp);
                    } else if (cp < 0x800) {
                        out.push_back((char)(0xC0 | (cp >> 6)));
                        out.push_back((char)(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        out.push_back((char)(0xE0 | (cp >> 12)));
                        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back((char)(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back((char)(0xF0 | (cp >> 18)));
                        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back((char)(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: return fail("bad escape");
                }
            } else {
                out.push_back((char)c);
            }
            if (out.size() > (1u << 24)) return fail("string too long");
        }
        return fail("unterminated string");
    }
    bool parse_arr(Json &out) {
        out.type = Json::Arr;
        ++p;
        ws();
        if (p < end && *p == ']') {
            ++p;
            return true;
        }
        while (true) {
            Json v;
            if (!parse_value(v)) return false;
            out.a.push_back(std::move(v));
            ws();
            if (p >= end) return fail("unterminated array");
            if (*p == ',') {
                ++p;
                continue;
            }
            if (*p == ']') {
                ++p;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }
    bool parse_obj(Json &out) {
        out.type = Json::Obj;
        ++p;
        ws();
        if (p < end && *p == '}') {
            ++p;
            return true;
        }
        while (true) {
            ws();
            if (p >= end || *p != '"') return fail("expected object key");
            std::string key;
            if (!parse_str(key)) return false;
            ws();
            if (p >= end || *p != ':') return fail("expected ':'");
            ++p;
            Json v;
            if (!parse_value(v)) return false;
            out.o.emplace_back(std::move(key), std::move(v));
            ws();
            if (p >= end) return fail("unterminated object");
            if (*p == ',') {
                ++p;
                continue;
            }
            if (*p == '}') {
                ++p;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }
};

static bool fb_parse_json(const uint8_t *data, size_t len, Json &out, std::string &err) {
    JsonParser jp;
    jp.p = reinterpret_cast<const char *>(data);
    jp.end = jp.p + len;
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) jp.p += 3;
    if (!jp.parse_value(out)) {
        err = jp.err;
        return false;
    }
    jp.ws();
    if (jp.p != jp.end) {
        err = "trailing data after json value";
        return false;
    }
    return true;
}

/* ---------------- dynamic (user/script bound) values ---------------- */

static const Json *fb_dyn_value(const Json *v) {
    for (int i = 0; i < 6 && v; i++) {
        if (v->type != Json::Obj) return v;
        const Json *val = v->get("value");
        if (!val) return nullptr;
        v = val;
    }
    return nullptr;
}

static bool fb_is_script_bound(const Json *v) {
    return v && v->type == Json::Obj && (v->get("script") != nullptr || v->get("animation") != nullptr);
}

static bool fb_json_num(const Json *v, double &out) {
    const Json *d = fb_dyn_value(v);
    if (!d) return false;
    if (d->type == Json::Num) {
        if (!std::isfinite(d->n)) return false;
        out = d->n;
        return true;
    }
    if (d->type == Json::Str) {
        const char *s = d->s.c_str();
        char *e = nullptr;
        double n = std::strtod(s, &e);
        if (e == s) return false;
        while (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') ++e;
        if (*e != '\0' || !std::isfinite(n)) return false;
        out = n;
        return true;
    }
    return false;
}

static bool fb_json_bool(const Json *v, bool &out) {
    const Json *d = fb_dyn_value(v);
    if (!d) return false;
    if (d->type == Json::Bool) {
        out = d->b;
        return true;
    }
    if (d->type == Json::Num) {
        out = d->n != 0.0;
        return true;
    }
    return false;
}

static bool fb_json_str(const Json *v, std::string &out) {
    const Json *d = fb_dyn_value(v);
    if (!d || d->type != Json::Str) return false;
    out = d->s;
    return true;
}

/* Reads up to `cap` numbers from an array or a whitespace/comma separated string. */
static int fb_json_vec(const Json *v, double *out, int cap) {
    const Json *d = fb_dyn_value(v);
    if (!d) return -1;
    int got = 0;
    if (d->type == Json::Arr) {
        for (const auto &e : d->a) {
            if (got >= cap) break;
            double n = 0;
            if (!fb_json_num(&e, n)) break;
            out[got++] = n;
        }
        return got > 0 ? got : -1;
    }
    if (d->type == Json::Str) {
        const char *p = d->s.c_str();
        while (*p && got < cap) {
            while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') ++p;
            if (!*p) break;
            char *e = nullptr;
            double n = std::strtod(p, &e);
            if (e == p || !std::isfinite(n)) return -1;
            out[got++] = n;
            p = e;
        }
        return got > 0 ? got : -1;
    }
    return -1;
}

/* ---------------- VFS: scene.pkg container or loose project files ---------------- */

struct PkgEntry {
    size_t abs = 0;
    uint32_t length = 0;
};

struct Vfs {
    bool from_pkg = false;
    std::string root;
    std::vector<uint8_t> pkg;
    std::map<std::string, PkgEntry> entries;
};

/*
 * PKGV container (little-endian): u32 magic_len; magic ("PKGV" + digits); u32 entry_count;
 * entries { u32 path_len; path; u32 offset; u32 length }; data_base after the table.
 * A 4-byte prefix before the magic is tolerated by probing offset 0 then 4.
 */
static bool fb_parse_pkg(Vfs &v, std::string &err) {
    const uint8_t *p = v.pkg.data();
    size_t n = v.pkg.size();
    size_t base_off = 0;
    bool found = false;
    for (size_t probe : {(size_t)0, (size_t)4}) {
        if (probe + 12 > n) continue;
        uint32_t magic_len = fb_rd_u32(p + probe);
        if (magic_len < 4 || magic_len > 64) continue;
        if (probe + 4 + (size_t)magic_len + 4 > n) continue;
        if (memcmp(p + probe + 4, "PKGV", 4) != 0) continue;
        base_off = probe;
        found = true;
        break;
    }
    if (!found) {
        err = "not a PKGV package";
        return false;
    }
    uint32_t magic_len = fb_rd_u32(p + base_off);
    size_t pos = base_off + 4 + (size_t)magic_len;
    uint32_t count = 0;
    if (pos + 4 > n) {
        err = "truncated entry count";
        return false;
    }
    count = fb_rd_u32(p + pos);
    pos += 4;
    if (count > 1000000) {
        err = "entry count too large";
        return false;
    }
    struct RawEntry {
        std::string name;
        uint32_t off;
        uint32_t len;
    };
    std::vector<RawEntry> raw;
    raw.reserve(std::min<uint32_t>(count, 4096));
    for (uint32_t i = 0; i < count; i++) {
        if (pos + 4 > n) {
            err = "truncated entry table";
            return false;
        }
        uint32_t plen = fb_rd_u32(p + pos);
        pos += 4;
        if (plen == 0 || plen > 4096) {
            err = "invalid entry path length";
            return false;
        }
        if (plen > n - pos || n - pos - plen < 8) {
            err = "truncated entry table";
            return false;
        }
        std::string name(reinterpret_cast<const char *>(p + pos), plen);
        pos += plen;
        uint32_t off = fb_rd_u32(p + pos);
        uint32_t len = fb_rd_u32(p + pos + 4);
        pos += 8;
        raw.push_back({std::move(name), off, len});
    }
    uint64_t data_base = pos;
    if (data_base > n) {
        err = "entry table out of bounds";
        return false;
    }
    for (const auto &r : raw) {
        if ((uint64_t)r.off + (uint64_t)r.len > (uint64_t)n - data_base) {
            err = "entry data out of bounds";
            return false;
        }
        std::string norm;
        if (!fb_normalize_rel(r.name, norm)) continue; /* unsafe entry names are ignored */
        if (v.entries.find(norm) == v.entries.end()) {
            v.entries[norm] = PkgEntry{(size_t)(data_base + r.off), r.len};
        }
    }
    return true;
}

static bool fb_vfs_open(const std::string &dir, Vfs &v, Diag &diag, int &err_code) {
    v.root = dir;
    while (v.root.size() > 1 && (v.root.back() == '/' || v.root.back() == '\\')) v.root.pop_back();
    std::error_code ec;
    if (!std::filesystem::is_directory(fb_u8path(dir), ec) || ec) {
        diag.add("project directory not found: '%s'", dir.c_str());
        err_code = -2;
        return false;
    }
    std::string pkg_path = fb_join_path(dir, "scene.pkg");
    if (fb_path_is_file(fb_u8path(pkg_path))) {
        std::string rerr;
        if (!fb_read_file(pkg_path, v.pkg, kMaxFileBytes, rerr)) {
            diag.add("scene.pkg: %s", rerr.c_str());
            err_code = -3;
            return false;
        }
        std::string perr;
        if (!fb_parse_pkg(v, perr)) {
            diag.add("scene.pkg: %s", perr.c_str());
            err_code = -3;
            return false;
        }
        v.from_pkg = true;
        return true;
    }
    v.from_pkg = false;
    return true;
}

static bool fb_vfs_read(const Vfs &v, const std::string &rel, std::vector<uint8_t> &out, std::string &err) {
    std::string norm;
    if (!fb_normalize_rel(rel, norm)) {
        err = "unsafe asset path '" + rel + "'";
        return false;
    }
    if (v.from_pkg) {
        auto it = v.entries.find(norm);
        if (it == v.entries.end()) {
            err = "missing asset '" + norm + "'";
            return false;
        }
        const uint8_t *b = v.pkg.data() + it->second.abs;
        out.assign(b, b + it->second.length);
        return true;
    }
    std::string full = fb_join_path(v.root, norm);
    if (!fb_path_is_file(fb_u8path(full))) {
        err = "missing asset '" + norm + "'";
        return false;
    }
    return fb_read_file(full, out, kMaxFileBytes, err);
}

static bool fb_vfs_exists(const Vfs &v, const std::string &rel) {
    std::string norm;
    if (!fb_normalize_rel(rel, norm)) return false;
    if (v.from_pkg) return v.entries.find(norm) != v.entries.end();
    return fb_path_is_file(fb_u8path(fb_join_path(v.root, norm)));
}

/* ---------------- LZ4 raw block decompression ---------------- */

/* Returns the number of bytes written, or (size_t)-1 on malformed input. */
static size_t fb_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    size_t ip = 0, op = 0;
    while (ip < src_len) {
        uint8_t token = src[ip++];
        size_t lit = token >> 4;
        if (lit == 15) {
            uint8_t b = 0;
            do {
                if (ip >= src_len) return (size_t)-1;
                b = src[ip++];
                lit += b;
            } while (b == 255);
        }
        if (lit > src_len - ip || lit > dst_cap - op) return (size_t)-1;
        if (lit > 0) memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip == src_len) break;
        if (ip + 2 > src_len) return (size_t)-1;
        size_t offset = (size_t)src[ip] | ((size_t)src[ip + 1] << 8);
        ip += 2;
        if (offset == 0 || offset > op) return (size_t)-1;
        size_t match = token & 15;
        if (match == 15) {
            uint8_t b = 0;
            do {
                if (ip >= src_len) return (size_t)-1;
                b = src[ip++];
                match += b;
            } while (b == 255);
        }
        match += 4;
        if (match > dst_cap - op) return (size_t)-1;
        for (size_t i = 0; i < match; i++) dst[op + i] = dst[op + i - offset];
        op += match;
    }
    return op;
}

/* ---------------- BC1 / BC2 / BC3 block decoding ---------------- */

static inline void fb_rgb565(uint16_t c, uint8_t &r, uint8_t &g, uint8_t &b) {
    unsigned rv = (c >> 11) & 31, gv = (c >> 5) & 63, bv = c & 31;
    r = (uint8_t)((rv << 3) | (rv >> 2));
    g = (uint8_t)((gv << 2) | (gv >> 4));
    b = (uint8_t)((bv << 3) | (bv >> 2));
}

/* Decodes the 8-byte color block into 16 RGBA texels (row-major, x fastest). */
static void fb_decode_color_block(const uint8_t *blk, uint8_t px[16][4], bool bc1) {
    uint16_t c0 = (uint16_t)(blk[0] | (blk[1] << 8));
    uint16_t c1 = (uint16_t)(blk[2] | (blk[3] << 8));
    uint8_t pal[4][4];
    fb_rgb565(c0, pal[0][0], pal[0][1], pal[0][2]);
    pal[0][3] = 255;
    fb_rgb565(c1, pal[1][0], pal[1][1], pal[1][2]);
    pal[1][3] = 255;
    if (!bc1 || c0 > c1) {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    uint32_t bits = fb_rd_u32(blk + 4);
    for (int i = 0; i < 16; i++) {
        int idx = (int)((bits >> (2 * i)) & 3);
        for (int k = 0; k < 4; k++) px[i][k] = pal[idx][k];
    }
}

/* ---------------- .tex decoding ---------------- */

/* One decoded image of a .tex container (still textures have one; animated/GIF
 * textures store one image per frame). */
struct TexImage {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> rgba;
};

/* One TEXS spritesheet frame: image index, duration in seconds, and the frame's own
 * (0,0)/(1,0)/(0,1) mapped into normalized image UVs: uv = corner + across*u + down*v.
 * TEXS stores corner (x, y) and both edge vectors in pixels of that image. */
struct TexFrame {
    int image = 0;
    double seconds = 0.0;
    double u0 = 0.0, v0 = 0.0; /* corner */
    double ax = 1.0, ay = 0.0; /* across: frame +u edge */
    double bx = 0.0, by = 1.0; /* down: frame +v edge */
};

struct Texture {
    int w = 0;
    int h = 0;
    bool nearest = false;
    std::vector<uint8_t> rgba;    /* image 0 (kept as the primary still image) */
    std::vector<TexImage> extra;  /* images 1..n-1 (animated textures) */
    std::vector<TexFrame> frames; /* TEXS frame table; empty for still textures */
    /* M3.4d: MP4 video texture decoded with win_video.cpp (Media Foundation); frames are
     * selected by the scene playback clock and loop at the discovered duration. */
    bool is_video = false;
    std::string video_path;
    FbVideo *video = nullptr;
    bool video_opened = false;
    bool video_failed = false;
    bool video_eof = false;
    bool video_have_next = false;
    bool video_have_frame = false;
    double video_fps = 10.0;
    double video_next_pts = 0.0;   /* ms of the prefetched frame */
    double video_cur_pts = 0.0;    /* ms of the frame currently in rgba */
    double video_duration = 0.0;   /* ms; discovered when the stream reaches EOF */
    std::vector<uint8_t> video_bgra;
    uint64_t video_frame_id = 0;   /* bumped each decoded frame (GPU re-upload key) */

    int image_count() const { return 1 + (int)extra.size(); }
    bool valid_image(int idx) const {
        if (idx == 0) return w > 0 && h > 0;
        return idx > 0 && idx <= (int)extra.size() && extra[(size_t)idx - 1].w > 0;
    }
    int image_w(int idx) const { return idx == 0 ? w : extra[(size_t)idx - 1].w; }
    int image_h(int idx) const { return idx == 0 ? h : extra[(size_t)idx - 1].h; }
    const uint8_t *image_rgba(int idx) const {
        return idx == 0 ? rgba.data() : extra[(size_t)idx - 1].rgba.data();
    }
};

/* Decodes one mip (format 0 RGBA8888, 8 RG88, 9 R8, 1/7 BC1, 2/6 BC2, 4 BC3). `src` holds
 * at least `src_len` bytes. */
static bool fb_decode_mip_rgba(uint32_t format, const uint8_t *src, size_t src_len, uint32_t w,
                               uint32_t h, uint32_t img_w, uint32_t img_h, TexImage &out,
                               std::string &err) {
    uint64_t bw = (uint64_t)(w + 3) / 4, bh = (uint64_t)(h + 3) / 4;
    uint64_t expected = 0;
    switch (format) {
    case 0: expected = (uint64_t)w * h * 4; break;
    case 8: expected = (uint64_t)w * h * 2; break;
    case 9: expected = (uint64_t)w * h; break;
    case 7: case 1: expected = bw * bh * 8; break;
    case 6: case 2: case 4: expected = bw * bh * 16; break;
    default: {
        char b[64];
        snprintf(b, sizeof(b), "unsupported texture format %u", format);
        err = b;
        return false;
    }
    }
    if ((uint64_t)src_len < expected) {
        err = "mip payload too small";
        return false;
    }
    int ow = (int)std::min(img_w, w), oh = (int)std::min(img_h, h);
    out.w = ow;
    out.h = oh;
    out.rgba.assign((size_t)ow * (size_t)oh * 4, 0);
    uint8_t *dst = out.rgba.data();
    if (format == 0) {
        for (int y = 0; y < oh; y++) {
            memcpy(dst + (size_t)y * ow * 4, src + (size_t)y * w * 4, (size_t)ow * 4);
        }
    } else if (format == 8) {
        for (int y = 0; y < oh; y++) {
            for (int x = 0; x < ow; x++) {
                const uint8_t *s = src + ((size_t)y * w + x) * 2;
                uint8_t *p = dst + ((size_t)y * ow + x) * 4;
                p[0] = s[0];
                p[1] = s[1];
                p[2] = 0;
                p[3] = 255;
            }
        }
    } else if (format == 9) {
        for (int y = 0; y < oh; y++) {
            for (int x = 0; x < ow; x++) {
                uint8_t v = src[(size_t)y * w + x];
                uint8_t *p = dst + ((size_t)y * ow + x) * 4;
                p[0] = v;
                p[1] = v;
                p[2] = v;
                p[3] = 255;
            }
        }
    } else {
        int blocks_x = (w + 3) / 4, blocks_y = (h + 3) / 4;
        bool bc1 = (format == 7 || format == 1);
        size_t bsize = bc1 ? 8 : 16;
        for (int by = 0; by < blocks_y; by++) {
            for (int bx = 0; bx < blocks_x; bx++) {
                const uint8_t *blk = src + ((size_t)by * blocks_x + bx) * bsize;
                uint8_t texels[16][4];
                if (bc1) {
                    fb_decode_color_block(blk, texels, true);
                } else if (format == 6 || format == 2) {
                    fb_decode_color_block(blk + 8, texels, false);
                    for (int i = 0; i < 16; i++) {
                        unsigned nib = (unsigned)((blk[i >> 1] >> (4 * (i & 1))) & 0xF);
                        texels[i][3] = (uint8_t)(nib * 17);
                    }
                } else { /* BC3 / DXT5 */
                    uint8_t a0 = blk[0], a1 = blk[1];
                    uint8_t atab[8];
                    atab[0] = a0;
                    atab[1] = a1;
                    if (a0 > a1) {
                        for (int k = 2; k < 8; k++)
                            atab[k] = (uint8_t)(((8 - k) * a0 + (k - 1) * a1) / 7);
                    } else {
                        for (int k = 2; k < 6; k++)
                            atab[k] = (uint8_t)(((6 - k) * a0 + (k - 1) * a1) / 5);
                        atab[6] = 0;
                        atab[7] = 255;
                    }
                    uint64_t abits = 0;
                    for (int i = 0; i < 6; i++) abits |= ((uint64_t)blk[2 + i]) << (8 * i);
                    fb_decode_color_block(blk + 8, texels, false);
                    for (int i = 0; i < 16; i++) {
                        int idx = (int)((abits >> (3 * i)) & 7);
                        texels[i][3] = atab[idx];
                    }
                }
                for (int ty = 0; ty < 4; ty++) {
                    int y = by * 4 + ty;
                    if (y >= oh) break;
                    for (int tx = 0; tx < 4; tx++) {
                        int x = bx * 4 + tx;
                        if (x >= ow) break;
                        memcpy(dst + ((size_t)y * ow + x) * 4, texels[ty * 4 + tx], 4);
                    }
                }
            }
        }
    }
    return true;
}

static bool fb_decode_tex(const uint8_t *d, size_t n, Texture &out, std::string &err) {
    auto fail = [&](const std::string &m) {
        err = m;
        return false;
    };
    if (n < 9 + 37 + 9 + 4) return fail("truncated .tex header");
    if (memcmp(d, "TEXV", 4) != 0 || d[8] != 0) return fail("bad TEXV magic");
    for (int i = 4; i < 8; i++)
        if (d[i] < '0' || d[i] > '9') return fail("bad TEXV version");
    size_t pos = 9;
    if (memcmp(d + pos, "TEXI", 4) != 0 || d[pos + 8] != 0) return fail("bad TEXI magic");
    pos += 9;
    uint32_t format = fb_rd_u32(d + pos);
    uint32_t flags = fb_rd_u32(d + pos + 4);
    uint32_t tex_w = fb_rd_u32(d + pos + 8);
    uint32_t tex_h = fb_rd_u32(d + pos + 12);
    uint32_t img_w = fb_rd_u32(d + pos + 16);
    uint32_t img_h = fb_rd_u32(d + pos + 20);
    pos += 28; /* includes the reserved u32 */
    if (img_w == 0) img_w = tex_w;
    if (img_h == 0) img_h = tex_h;
    if (img_w == 0 || img_h == 0 || img_w > kMaxDimension || img_h > kMaxDimension) return fail("invalid image size");
    if ((uint64_t)img_w * img_h > kMaxPixels) return fail("texture too large");
    if (pos + 9 + 4 > n) return fail("truncated .tex container");
    if (memcmp(d + pos, "TEXB000", 7) != 0 || d[pos + 7] < '1' || d[pos + 7] > '4' || d[pos + 8] != 0)
        return fail("bad TEXB magic");
    int ver = d[pos + 7] - '0';
    pos += 9;
    uint32_t image_count = fb_rd_u32(d + pos);
    pos += 4;
    if (image_count == 0 || image_count > 4096) return fail("invalid image count");
    if (ver >= 3) {
        if (pos + 4 > n) return fail("truncated .tex container header");
        int32_t free_fmt = (int32_t)fb_rd_u32(d + pos);
        pos += 4;
        uint32_t is_video = 0;
        if (ver == 4) {
            if (pos + 4 > n) return fail("truncated .tex container header");
            is_video = fb_rd_u32(d + pos);
            pos += 4;
        }
        /* -1 (FIF_UNKNOWN) = raw GPU pixels; other ids are embedded FreeImage images. */
        if (free_fmt != -1) return fail("embedded FreeImage texture is unsupported");
        if (is_video == 1) return fail("embedded MP4 texture is unsupported");
    }

    out.w = 0;
    out.h = 0;
    out.nearest = (flags & 0x01) != 0;
    out.rgba.clear();
    out.extra.clear();
    out.frames.clear();
    std::vector<int> image_pw(image_count, 0), image_ph(image_count, 0);

    for (uint32_t img = 0; img < image_count; img++) {
        if (pos + 4 > n) return fail("truncated mip table");
        uint32_t mip_count = fb_rd_u32(d + pos);
        pos += 4;
        if (mip_count == 0 || mip_count > 64) return fail("invalid mip count");
        for (uint32_t mip = 0; mip < mip_count; mip++) {
            if (pos + 8 > n) return fail("truncated mip header");
            uint32_t w = fb_rd_u32(d + pos), h = fb_rd_u32(d + pos + 4);
            pos += 8;
            if (w == 0 || h == 0 || w > kMaxDimension || h > kMaxDimension) return fail("invalid mip size");
            if ((uint64_t)w * h > kMaxPixels) return fail("mip too large");
            uint32_t is_lz4 = 0, decomp = 0;
            if (ver >= 2) {
                if (pos + 8 > n) return fail("truncated mip header");
                is_lz4 = fb_rd_u32(d + pos);
                decomp = fb_rd_u32(d + pos + 4);
                pos += 8;
            }
            if (pos + 4 > n) return fail("truncated mip header");
            uint32_t byte_count = fb_rd_u32(d + pos);
            pos += 4;
            if ((uint64_t)pos + byte_count > n) return fail("texture payload out of bounds");
            const uint8_t *payload = d + pos;
            if (mip == 0) {
                std::vector<uint8_t> raw;
                const uint8_t *src = nullptr;
                size_t src_len = 0;
                if (is_lz4) {
                    if (decomp == 0 || decomp > kMaxPixels * 4ull * 4ull) return fail("invalid lz4 decompressed size");
                    raw.resize(decomp);
                    size_t got = fb_lz4_decompress(payload, byte_count, raw.data(), raw.size());
                    if (got == (size_t)-1 || got != decomp) return fail("lz4 block decode failed");
                    src = raw.data();
                    src_len = raw.size();
                } else {
                    src = payload;
                    src_len = byte_count;
                }
                TexImage decoded;
                if (!fb_decode_mip_rgba(format, src, src_len, w, h, img_w, img_h, decoded, err))
                    return false;
                image_pw[img] = decoded.w;
                image_ph[img] = decoded.h;
                if (img == 0) {
                    out.w = decoded.w;
                    out.h = decoded.h;
                    out.rgba = std::move(decoded.rgba);
                } else {
                    out.extra.push_back(std::move(decoded));
                }
            }
            pos += byte_count;
        }
    }

    /* Optional TEXS spritesheet frame table after the images (magic "TEXS0001".."TEXS0003").
     * Malformed tables leave the texture still (no frames) rather than failing the image. */
    if (pos + 9 + 4 <= n && memcmp(d + pos, "TEXS000", 7) == 0 && d[pos + 7] >= '1' &&
        d[pos + 7] <= '3' && d[pos + 8] == 0) {
        int sver = d[pos + 7] - '0';
        size_t p = pos + 9;
        uint32_t fc = fb_rd_u32(d + p);
        p += 4;
        bool ok = fc > 0 && fc <= 65536;
        if (ok && sver == 3) {
            if (p + 8 > n) ok = false;
            else p += 8; /* gif width/height (frames describe their own size) */
        }
        if (ok && (uint64_t)p + (uint64_t)fc * 32ull > (uint64_t)n) ok = false;
        std::vector<TexFrame> frames;
        if (ok) {
            frames.reserve(fc);
            for (uint32_t i = 0; i < fc && ok; i++) {
                uint32_t image = fb_rd_u32(d + p);
                float secs_f = 0.0f;
                memcpy(&secs_f, d + p + 4, 4);
                double vals[6];
                for (int k = 0; k < 6; k++) {
                    if (sver == 1) {
                        int32_t iv = (int32_t)fb_rd_u32(d + p + 8 + (size_t)k * 4);
                        vals[k] = (double)iv;
                    } else {
                        float fv = 0.0f;
                        memcpy(&fv, d + p + 8 + (size_t)k * 4, 4);
                        vals[k] = (double)fv;
                    }
                }
                p += 32;
                if (image >= image_count || !out.valid_image((int)image) || !std::isfinite(secs_f) ||
                    secs_f < 0.0f) {
                    ok = false;
                    break;
                }
                for (int k = 0; k < 6; k++)
                    if (!std::isfinite(vals[k])) ok = false;
                if (!ok) break;
                double iw = (double)image_pw[image], ih = (double)image_ph[image];
                if (iw <= 0 || ih <= 0) { ok = false; break; }
                TexFrame f;
                f.image = (int)image;
                f.seconds = (double)secs_f;
                f.u0 = vals[0] / iw;
                f.v0 = vals[1] / ih;
                f.ax = vals[2] / iw;
                f.ay = vals[3] / ih;
                f.bx = vals[4] / iw;
                f.by = vals[5] / ih;
                frames.push_back(f);
            }
        }
        if (ok && !frames.empty()) out.frames = std::move(frames);
    }
    return true;
}

/* ---------------- scene model ---------------- */

struct Mat2 {
    double a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0;
};

static Mat2 fb_mat_mul(const Mat2 &m, const Mat2 &n) {
    Mat2 r;
    r.a = m.a * n.a + m.b * n.c;
    r.b = m.a * n.b + m.b * n.d;
    r.c = m.c * n.a + m.d * n.c;
    r.d = m.c * n.b + m.d * n.d;
    r.tx = m.a * n.tx + m.b * n.ty + m.tx;
    r.ty = m.c * n.tx + m.d * n.ty + m.ty;
    return r;
}

static bool fb_mat_finite(const Mat2 &m) {
    return std::isfinite(m.a) && std::isfinite(m.b) && std::isfinite(m.c) && std::isfinite(m.d) &&
           std::isfinite(m.tx) && std::isfinite(m.ty);
}

/* ---- M3.2n .mdl puppet warp mesh (clean-room parser from docs/formats/mdl.md notes) ----
 * Supports MDLV#### mesh submeshes (interleaved position/normal/tangent/blend index+weight/
 * uv/uv4, u16 indices), MDLS#### skeleton (bind matrices, optional default assembled pose),
 * rest-pose skinning: M_skin[i] = W_pose[i] * inverse(W_bind[i]). MDLA animations, MDAT
 * attachments and channelmap submeshes are parsed around/skipped (not rendered yet). */
struct Mat4 {
    double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; /* column-major */
};
static Mat4 fb_m4_mul(const Mat4 &a, const Mat4 &b) {
    Mat4 r;
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++) {
            double s = 0.0;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = s;
        }
    return r;
}
static bool fb_m4_inv(const Mat4 &in, Mat4 &out) {
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? in.m[c * 4 + r] : (c - 4 == r ? 1.0 : 0.0);
    for (int col = 0; col < 4; col++) {
        int piv = col;
        for (int r = col + 1; r < 4; r++)
            if (std::fabs(a[r][col]) > std::fabs(a[piv][col])) piv = r;
        if (!(std::fabs(a[piv][col]) > 1e-12) || !std::isfinite(a[piv][col])) return false;
        if (piv != col)
            for (int c = 0; c < 8; c++) std::swap(a[col][c], a[piv][c]);
        const double d = a[col][col];
        for (int c = 0; c < 8; c++) a[col][c] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; c++) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out.m[c * 4 + r] = a[r][c + 4];
    return true;
}
struct MdlCursor {
    const uint8_t *p = nullptr;
    size_t n = 0, o = 0;
    bool need(size_t k) const { return o <= n && k <= n - o; }
    bool u8(uint8_t &v) { if (!need(1)) return false; v = p[o++]; return true; }
    bool u16(uint16_t &v) { if (!need(2)) return false; v = (uint16_t)(p[o] | (p[o + 1] << 8)); o += 2; return true; }
    bool u32(uint32_t &v) {
        if (!need(4)) return false;
        v = (uint32_t)p[o] | ((uint32_t)p[o + 1] << 8) | ((uint32_t)p[o + 2] << 16) | ((uint32_t)p[o + 3] << 24);
        o += 4;
        return true;
    }
    bool i32(int32_t &v) { uint32_t u = 0; if (!u32(u)) return false; v = (int32_t)u; return true; }
    bool f32(float &v) { uint32_t u = 0; if (!u32(u)) return false; std::memcpy(&v, &u, 4); return true; }
    bool fd(double &v) { float f = 0; if (!f32(f)) return false; v = (double)f; return true; }
    bool cstr(std::string &s) {
        s.clear();
        for (size_t i = 0; i < 1024; i++) {
            uint8_t c = 0;
            if (!u8(c)) return false;
            if (c == 0) return true;
            s.push_back((char)c);
        }
        return false;
    }
    bool magic9(char out[10]) {
        if (!need(9)) return false;
        std::memcpy(out, p + o, 9);
        out[9] = '\0';
        o += 9;
        return out[8] == '\0';
    }
};
struct PuppetVertex {
    float x = 0.0f, y = 0.0f; /* current local position (after skinning, scene units, y up) */
    float ox = 0.0f, oy = 0.0f; /* authored bind-pose local position (animation base) */
    float u = 0.0f, v = 0.0f; /* normalized texture coordinates */
    int bone[4] = {0, 0, 0, 0};
    float weight[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    bool skinned = false;
};
struct MdlKey {
    float pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0}, scale[3] = {1, 1, 1};
};
struct MdlClip {
    uint32_t id = 0;
    std::string name, mode; /* "loop" | "mirror" | "single" */
    float fps = 30.0f;
    uint32_t frame_count = 0;
    std::vector<std::vector<MdlKey>> bone_tracks; /* [bone] -> frame_count + 1 keyframes */
    std::vector<std::vector<float>> extra_tracks;
};
struct MdlAttachment {
    std::string name;
    int bone = 0;
    Mat4 local;
};
struct MdlBone {
    std::string name;
    int parent = -1;
    Mat4 bind_local, pose_local, bind_world, inv_bind, rest_world;
    double base_pos[3] = {0, 0, 0}, base_rot[3] = {0, 0, 0}, base_scale[3] = {1, 1, 1};
};
struct PuppetChannelVert {
    float x = 0.0f, y = 0.0f; /* current local position (after skinning) */
    float ox = 0.0f, oy = 0.0f; /* authored bind-pose local position */
    float u = 0.0f, v = 0.0f; /* overlay texture coordinates (from a_TexCoordVec4 or a_TexCoord) */
    int bone[4] = {0, 0, 0, 0};
    float weight[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    bool skinned = false;
};
/* M3.2r: MDLV kind-2 auxiliary blend-overlay submesh (puppettexturechannels subset). */
struct PuppetChannelMesh {
    std::string material;
    int blend_channels = 1;
    std::vector<PuppetChannelVert> verts;
    std::vector<uint32_t> indices;
    std::shared_ptr<Texture> tex; /* overlay texture loaded from `material` at scene open */
};
/* M3.2s: clean-room puppet state machines / 1D blend animations (model JSON "statemachines"). */
struct SmParameter {
    std::string name;
    double min = 0.0, max = 1.0, def = 0.0;
};
struct SmSample {
    uint32_t animation = 0;
    double threshold = 0.0;
};
struct SmBlendAnim {
    std::string parameter;
    std::vector<SmSample> samples;
};
struct SmState {
    std::string name, blend; /* blend: name in SmDef::blends; otherwise animation clip id */
    uint32_t animation = 0;
    bool loop = true;
    double rate = 1.0;
};
struct SmTransition {
    std::string from, to, on; /* on == "complete" or a target name */
    double blend = 0.0;
};
struct SmTarget {
    std::string name, entry;
};
struct SmDef {
    std::string name, initial;
    std::vector<SmState> states;
    std::vector<SmTransition> transitions;
    std::vector<SmTarget> targets;
    std::vector<SmParameter> params;
    std::map<std::string, SmBlendAnim> blends;
};
struct StatemachineRuntime {
    bool active = false;
    std::string current, from_state, requested_target;
    double state_time = 0.0, from_time = 0.0, last_t = 0.0;
    bool transitioning = false;
    double blend_elapsed = 0.0, blend_dur = 0.0;
    std::map<std::string, double> params;
};
struct PuppetAnimRuntime;
struct ScriptCtx;
struct PuppetMesh {
    std::string material;          /* primary submesh material path from MDLV (may be empty) */
    std::vector<PuppetVertex> verts;
    std::vector<uint32_t> indices; /* triangle list */
    std::vector<PuppetChannelMesh> channels; /* MDLV kind-2 overlay submeshes */
    std::vector<MdlBone> bones;
    std::vector<MdlClip> clips;
    std::vector<MdlAttachment> attachments;
    std::map<std::string, SmDef> state_machines; /* M3.2s clean-room state machines (model JSON) */
    int bone_count = 0;
    bool has_skin = false;
    bool has_animation_section = false;
};
struct PuppetPose {
    std::vector<float> vx, vy;       /* animated local vertex positions (one per mesh vertex) */
    std::vector<Mat4> bone_world;    /* animated bone world (layer-local) matrices */
    std::vector<std::vector<float>> ch_vx, ch_vy; /* per channel submesh skinned local positions */
    std::vector<double> ch_weight;                /* per channel submesh opacity 0..1 from MDLA extra tracks */
};

/* R = Rz(rz) * Ry(ry) * Rx(rx), matrix = T(pos) * R * S(scale) (column-major 4x4). */
static Mat4 fb_m4_trs(const double pos[3], const double rot[3], const double scale[3]) {
    const double cx = std::cos(rot[0]), sx = std::sin(rot[0]);
    const double cy = std::cos(rot[1]), sy = std::sin(rot[1]);
    const double cz = std::cos(rot[2]), sz = std::sin(rot[2]);
    const double r00 = cz * cy, r01 = cz * sy * sx - sz * cx, r02 = cz * sy * cx + sz * sx;
    const double r10 = sz * cy, r11 = sz * sy * sx + cz * cx, r12 = sz * sy * cx - cz * sx;
    const double r20 = -sy, r21 = cy * sx, r22 = cy * cx;
    Mat4 m;
    m.m[0] = r00 * scale[0];
    m.m[1] = r10 * scale[0];
    m.m[2] = r20 * scale[0];
    m.m[3] = 0.0;
    m.m[4] = r01 * scale[1];
    m.m[5] = r11 * scale[1];
    m.m[6] = r21 * scale[1];
    m.m[7] = 0.0;
    m.m[8] = r02 * scale[2];
    m.m[9] = r12 * scale[2];
    m.m[10] = r22 * scale[2];
    m.m[11] = 0.0;
    m.m[12] = pos[0];
    m.m[13] = pos[1];
    m.m[14] = pos[2];
    m.m[15] = 1.0;
    return m;
}

/* Decomposes an affine TRS matrix into pos / Euler XYZ (radians) / scale. */
static bool fb_m4_decompose(const Mat4 &m, double pos[3], double rot[3], double scale[3]) {
    pos[0] = m.m[12];
    pos[1] = m.m[13];
    pos[2] = m.m[14];
    double c0[3] = {m.m[0], m.m[1], m.m[2]};
    double c1[3] = {m.m[4], m.m[5], m.m[6]};
    double c2[3] = {m.m[8], m.m[9], m.m[10]};
    double s0 = std::sqrt(c0[0] * c0[0] + c0[1] * c0[1] + c0[2] * c0[2]);
    double s1 = std::sqrt(c1[0] * c1[0] + c1[1] * c1[1] + c1[2] * c1[2]);
    double s2 = std::sqrt(c2[0] * c2[0] + c2[1] * c2[1] + c2[2] * c2[2]);
    if (!(s0 > 1e-12) || !(s1 > 1e-12) || !(s2 > 1e-12)) return false;
    /* negative determinant: mirror on X. */
    const double det = (c0[0] * (c1[1] * c2[2] - c1[2] * c2[1]) - c0[1] * (c1[0] * c2[2] - c1[2] * c2[0]) +
                        c0[2] * (c1[0] * c2[1] - c1[1] * c2[0]));
    if (det < 0.0) s0 = -s0;
    scale[0] = s0;
    scale[1] = s1;
    scale[2] = s2;
    const double R[3][3] = {{c0[0] / s0, c1[0] / s1, c2[0] / s2},
                            {c0[1] / s0, c1[1] / s1, c2[1] / s2},
                            {c0[2] / s0, c1[2] / s1, c2[2] / s2}};
    const double sy = std::clamp(-R[2][0], -1.0, 1.0);
    if (std::fabs(sy) < 0.999999) {
        rot[1] = std::asin(sy);
        rot[0] = std::atan2(R[2][1], R[2][2]);
        rot[2] = std::atan2(R[1][0], R[0][0]);
    } else {
        rot[1] = std::asin(sy);
        rot[0] = std::atan2(-R[1][2], R[1][1]);
        rot[2] = 0.0;
    }
    return std::isfinite(pos[0]) && std::isfinite(rot[0]) && std::isfinite(rot[1]) && std::isfinite(rot[2]);
}

static bool fb_mdl_parse(const uint8_t *data, size_t size, const std::string &label, PuppetMesh &out, Diag &diag) {
    out = PuppetMesh();
    auto bad = [&](const char *why) {
        diag.add("%s: puppet .mdl skipped (%s)", label.c_str(), why);
        return false;
    };
    if (!data || size < 9 + 12) return bad("file too small");
    MdlCursor r;
    r.p = data;
    r.n = size;
    char magic[10];
    if (!r.magic9(magic) || std::memcmp(magic, "MDLV", 4) != 0) return bad("missing MDLV header");
    int ver = 0;
    for (int i = 4; i < 8; i++) {
        if (magic[i] < '0' || magic[i] > '9') return bad("bad MDLV version");
        ver = ver * 10 + (magic[i] - '0');
    }
    uint32_t model_flags = 0, material_count = 0, submesh_count = 0;
    if (!r.u32(model_flags) || !r.u32(material_count) || !r.u32(submesh_count)) return bad("truncated header");
    if (submesh_count == 0 || submesh_count > 64) return bad("bad submesh count");
    const uint32_t kKnownFlags = 0x00000001u | 0x00000002u | 0x00000004u | 0x00800000u | 0x01000000u | 0x00000008u |
                                0x00000020u;
    bool got_mesh = false;
    for (uint32_t si = 0; si < submesh_count; si++) {
        const uint32_t mc = std::max<uint32_t>(material_count, 1u);
        std::string mat0;
        for (uint32_t mi = 0; mi < mc; mi++) {
            std::string mp;
            if (!r.cstr(mp)) return bad("truncated material path");
            if (mi == 0) mat0 = mp;
        }
        uint32_t kind = 0;
        if (!r.u32(kind)) return bad("truncated submesh kind");
        if (kind != 0 && kind != 2) return bad("unknown submesh kind");
        uint32_t channel_blend_count = 1;
        if (kind == 2) {
            if (!r.u32(channel_blend_count)) return bad("truncated channelmap submesh");
        }
        uint32_t vflags = model_flags;
        if (ver >= 17) {
            for (int k = 0; k < 6; k++) {
                float f = 0;
                if (!r.f32(f)) return bad("truncated submesh bounds");
            }
            if (!r.u32(vflags)) return bad("truncated vertex flags");
        }
        if (vflags & ~kKnownFlags) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "unsupported vertex flags 0x%08x", vflags);
            return bad(buf);
        }
        uint32_t vbl = 0, ibl = 0;
        if (!r.u32(vbl)) return bad("truncated vertex byte length");
        size_t stride = 0;
        if (vflags & 0x1u) stride += 12;        /* position */
        if (vflags & 0x2u) stride += 12;        /* normal */
        if (vflags & 0x4u) stride += 16;        /* tangent4 */
        if (vflags & 0x800000u) stride += 16;   /* blend indices (u32 x4) */
        if (vflags & 0x1000000u) stride += 16;  /* blend weights (f32 x4) */
        if (vflags & 0x8u) stride += 8;         /* texcoord */
        if (vflags & 0x20u) stride += 16;       /* texcoord vec4 */
        if (stride == 0 || (vbl % stride) != 0) return bad("bad vertex buffer size");
        const size_t vcount = vbl / stride;
        if (vcount == 0 || vcount > 20000) return bad("too many or no vertices");
        if (!r.need(vbl)) return bad("truncated vertex data");
        const size_t vstart = r.o;
        r.o += vbl;
        if (!r.u32(ibl)) return bad("truncated index byte length");
        if ((ibl % 2) != 0 || ((ibl / 2) % 3) != 0) return bad("bad index buffer size");
        const size_t icount = ibl / 2;
        if (icount > 120000) return bad("too many indices");
        if (!r.need(ibl)) return bad("truncated index data");
        const size_t istart = r.o;
        r.o += ibl;
        if (ver >= 23) {
            uint32_t pad = 0;
            if (!r.u32(pad)) return bad("truncated MDLV trailer");
            uint16_t pad2 = 0;
            if (!r.u16(pad2)) return bad("truncated MDLV trailer");
        }
        if (kind == 2) {
            /* M3.2r: channelmap / blend-overlay auxiliary submesh (rigid single-bone or weighted). */
            if (!(vflags & 0x1u)) return bad("channel submesh has no positions");
            if (!(vflags & 0x20u) && !(vflags & 0x8u)) return bad("channel submesh has no texcoords");
            if (out.channels.size() >= 16) return bad("too many channel submeshes");
            PuppetChannelMesh ch;
            ch.material = mat0;
            ch.blend_channels = (int)std::clamp<uint32_t>(channel_blend_count, 1u, 16u);
            const uint8_t *vb = data + vstart;
            for (size_t vi = 0; vi < vcount; vi++) {
                const uint8_t *vp = vb + vi * stride;
                size_t vo = 0;
                auto rf = [&]() {
                    float f = 0;
                    std::memcpy(&f, vp + vo, 4);
                    vo += 4;
                    return f;
                };
                auto ru = [&]() {
                    uint32_t u = 0;
                    std::memcpy(&u, vp + vo, 4);
                    vo += 4;
                    return u;
                };
                PuppetChannelVert cv;
                cv.x = rf();
                cv.y = rf();
                (void)rf(); /* z */
                if (vflags & 0x2u) vo += 12;
                if (vflags & 0x4u) vo += 16;
                bool has_bones = false;
                if (vflags & 0x800000u) {
                    for (int k = 0; k < 4; k++) cv.bone[k] = (int)ru();
                    has_bones = true;
                }
                if (vflags & 0x1000000u) {
                    for (int k = 0; k < 4; k++) cv.weight[k] = rf();
                    cv.skinned = true;
                } else if (has_bones) {
                    cv.skinned = true; /* WE rigid 1-bone convention: weight[0] = 1 */
                }
                if (vflags & 0x8u) {
                    cv.u = rf();
                    cv.v = rf();
                }
                if (vflags & 0x20u) {
                    const float u4 = rf();
                    const float v4 = rf();
                    (void)rf();
                    (void)rf();
                    if (!(vflags & 0x8u)) {
                        cv.u = u4;
                        cv.v = v4;
                    }
                }
                if (!std::isfinite(cv.x) || !std::isfinite(cv.y) || !std::isfinite(cv.u) || !std::isfinite(cv.v))
                    return bad("non-finite channel vertex");
                cv.ox = cv.x;
                cv.oy = cv.y;
                ch.verts.push_back(cv);
            }
            ch.indices.resize(icount);
            for (size_t ii = 0; ii < icount; ii++) {
                uint16_t idx = (uint16_t)(data[istart + ii * 2] | (data[istart + ii * 2 + 1] << 8));
                if ((size_t)idx >= vcount) return bad("channel index out of range");
                ch.indices[ii] = idx;
            }
            out.channels.push_back(std::move(ch));
            continue;
        }
        if (got_mesh) continue; /* ponytail: only the first renderable submesh renders */
        if (!(vflags & 0x1u)) return bad("puppet mesh has no positions");
        if (!(vflags & 0x8u)) return bad("puppet mesh has no texcoords");
        const uint8_t *vb = data + vstart;
        for (size_t vi = 0; vi < vcount; vi++) {
            const uint8_t *vp = vb + vi * stride;
            size_t vo = 0;
            auto rf = [&]() {
                float f = 0;
                std::memcpy(&f, vp + vo, 4);
                vo += 4;
                return f;
            };
            auto ru = [&]() {
                uint32_t u = 0;
                std::memcpy(&u, vp + vo, 4);
                vo += 4;
                return u;
            };
            PuppetVertex pvx;
            pvx.x = rf();
            pvx.y = rf();
            (void)rf(); /* z */
            if (vflags & 0x2u) vo += 12;
            if (vflags & 0x4u) vo += 16;
            if (vflags & 0x800000u) {
                for (int k = 0; k < 4; k++) pvx.bone[k] = (int)ru();
            }
            if (vflags & 0x1000000u) {
                for (int k = 0; k < 4; k++) pvx.weight[k] = rf();
                pvx.skinned = true;
            }
            if (vflags & 0x8u) {
                pvx.u = rf();
                pvx.v = rf();
            }
            if (vflags & 0x20u) vo += 16;
            if (!std::isfinite(pvx.x) || !std::isfinite(pvx.y) || !std::isfinite(pvx.u) || !std::isfinite(pvx.v))
                return bad("non-finite vertex");
            pvx.ox = pvx.x;
            pvx.oy = pvx.y;
            out.verts.push_back(pvx);
        }
        out.indices.resize(icount);
        for (size_t ii = 0; ii < icount; ii++) {
            uint16_t idx = (uint16_t)(data[istart + ii * 2] | (data[istart + ii * 2 + 1] << 8));
            if ((size_t)idx >= vcount) return bad("index out of range");
            out.indices[ii] = idx;
        }
        out.material = mat0;
        got_mesh = true;
    }    if (!got_mesh) return bad("no renderable submesh");

    /* Optional MDLS skeleton section. */
    const size_t after_mesh = r.o;
    if (r.need(9)) {
        char sm[10];
        r.magic9(sm);
        if (std::memcmp(sm, "MDLS", 4) == 0) {
            uint32_t sec_end = 0, bone_count = 0;
            if (!r.u32(sec_end) || !r.u32(bone_count)) return bad("truncated skeleton header");
            if (bone_count == 0 || bone_count > 256 || sec_end > size || sec_end < r.o)
                return bad("invalid skeleton header");
            std::vector<int> parent(bone_count, -1);
            std::vector<Mat4> bind_local(bone_count), bind_world(bone_count), pose_local(bone_count),
                pose_world(bone_count), skin(bone_count);
            out.bones.resize(bone_count);
            for (uint32_t bi = 0; bi < bone_count; bi++) {
                std::string bname, constraints;
                uint32_t flags = 0, mbytes = 0;
                int32_t par = -1;
                if (!r.cstr(bname) || !r.u32(flags) || !r.i32(par) || !r.u32(mbytes)) return bad("truncated bone");
                if (mbytes != 64) return bad("bone matrix is not 4x4");
                for (int k = 0; k < 16; k++)
                    if (!r.fd(bind_local[bi].m[k])) return bad("truncated bone matrix");
                if (!r.cstr(constraints)) return bad("truncated bone constraints");
                if (par < -1 || par >= (int32_t)bone_count || par == (int32_t)bi) return bad("bad bone parent");
                parent[bi] = par;
                out.bones[bi].name = bname;
                out.bones[bi].parent = par;
                out.bones[bi].bind_local = bind_local[bi];
            }
            uint8_t f0 = 0, f1 = 0, has_default = 0;
            if (!r.u8(f0) || !r.u8(f1) || !r.u8(has_default)) return bad("truncated skeleton tail");
            for (uint32_t bi = 0; bi < bone_count; bi++) pose_local[bi] = bind_local[bi];
            if (has_default) {
                for (uint32_t bi = 0; bi < bone_count; bi++)
                    for (int k = 0; k < 16; k++)
                        if (!r.fd(pose_local[bi].m[k])) return bad("truncated default pose");
            }
            if (r.o > sec_end) return bad("skeleton overruns section");
            r.o = sec_end;
            out.bone_count = (int)bone_count;
            std::vector<char> done_b(bone_count, 0), done_p(bone_count, 0);
            auto resolve = [&](auto &&self, int i, const std::vector<Mat4> &loc, std::vector<Mat4> &world,
                               std::vector<char> &done, int depth) -> bool {
                if (i < 0) return false;
                if (done[(size_t)i]) return true;
                if (depth > 128) return false;
                const int p = parent[(size_t)i];
                if (p < 0) world[(size_t)i] = loc[(size_t)i];
                else {
                    if (!self(self, p, loc, world, done, depth + 1)) return false;
                    world[(size_t)i] = fb_m4_mul(world[(size_t)p], loc[(size_t)i]);
                }
                done[(size_t)i] = 1;
                return true;
            };
            for (uint32_t bi = 0; bi < bone_count; bi++) {
                if (!resolve(resolve, (int)bi, bind_local, bind_world, done_b, 0) ||
                    !resolve(resolve, (int)bi, pose_local, pose_world, done_p, 0))
                    return bad("invalid bone hierarchy");
                Mat4 invb;
                if (!fb_m4_inv(bind_world[bi], invb)) return bad("singular bind matrix");
                skin[bi] = fb_m4_mul(pose_world[bi], invb);
                MdlBone &bone = out.bones[bi];
                bone.pose_local = pose_local[bi];
                bone.bind_world = bind_world[bi];
                bone.inv_bind = invb;
                if (!fb_m4_decompose(pose_local[bi], bone.base_pos, bone.base_rot, bone.base_scale))
                    return bad("cannot decompose bone pose");
                bone.rest_world = pose_world[bi];
            }
            out.has_skin = true;
            for (PuppetVertex &pvx : out.verts) {
                if (!pvx.skinned) continue;
                double wsum = 0.0;
                for (int k = 0; k < 4; k++) wsum += (double)pvx.weight[k];
                if (!(wsum > 1e-9)) continue; /* zero weights keep the rest position */
                double sx = 0.0, sy = 0.0, sw = 0.0;
                for (int k = 0; k < 4; k++) {
                    const double wk = (double)pvx.weight[k];
                    if (wk == 0.0) continue;
                    const int bi = pvx.bone[k];
                    if (bi < 0 || (uint32_t)bi >= bone_count) return bad("blend index out of range");
                    const Mat4 &M = skin[(size_t)bi];
                    sx += wk * (M.m[0] * pvx.ox + M.m[4] * pvx.oy + M.m[12]);
                    sy += wk * (M.m[1] * pvx.ox + M.m[5] * pvx.oy + M.m[13]);
                    sw += wk;
                }
                pvx.x = (float)(sx / sw);
                pvx.y = (float)(sy / sw);
                if (!std::isfinite(pvx.x) || !std::isfinite(pvx.y)) return bad("non-finite skinned vertex");
            }
            for (PuppetChannelMesh &ch : out.channels) {
                for (PuppetChannelVert &cv : ch.verts) {
                    if (!cv.skinned) continue;
                    double wsum = 0.0;
                    for (int k = 0; k < 4; k++) wsum += (double)cv.weight[k];
                    if (!(wsum > 1e-9)) continue;
                    double sx = 0.0, sy = 0.0, sw = 0.0;
                    for (int k = 0; k < 4; k++) {
                        const double wk = (double)cv.weight[k];
                        if (wk == 0.0) continue;
                        const int bi = cv.bone[k];
                        if (bi < 0 || (uint32_t)bi >= bone_count)
                            return bad("channel blend index out of range");
                        const Mat4 &M = skin[(size_t)bi];
                        sx += wk * (M.m[0] * cv.ox + M.m[4] * cv.oy + M.m[12]);
                        sy += wk * (M.m[1] * cv.ox + M.m[5] * cv.oy + M.m[13]);
                        sw += wk;
                    }
                    cv.x = (float)(sx / sw);
                    cv.y = (float)(sy / sw);
                    if (!std::isfinite(cv.x) || !std::isfinite(cv.y))
                        return bad("non-finite skinned channel vertex");
                }
            }
        } else {
            r.o = after_mesh; /* unknown/other section: stop parsing sections */
        }
    }

    /* Subsequent tagged sections: MDAT0001 attachments, MDLA0005 animation clips. */
    while (r.need(9)) {
        char nm[10];
        std::memcpy(nm, data + r.o, 9);
        nm[9] = '\0';
        if (std::memcmp(nm, "MDAT", 4) == 0) {
            r.o += 9;
            uint32_t sec_end = 0;
            if (!r.u32(sec_end)) return bad("truncated MDAT header");
            uint16_t acount = 0;
            if (!r.u16(acount)) return bad("truncated MDAT header");
            if (sec_end > size || sec_end < r.o || acount > 512) return bad("invalid MDAT header");
            for (uint16_t ai = 0; ai < acount; ai++) {
                uint16_t bone_idx = 0;
                std::string aname;
                if (!r.u16(bone_idx) || !r.cstr(aname)) return bad("truncated attachment");
                MdlAttachment att;
                att.name = aname;
                att.bone = (int)bone_idx;
                for (int k = 0; k < 16; k++)
                    if (!r.fd(att.local.m[k])) return bad("truncated attachment matrix");
                if (bone_idx >= out.bones.size() || !std::isfinite(att.local.m[12]) ||
                    !std::isfinite(att.local.m[13]))
                    return bad("attachment bone out of range");
                out.attachments.push_back(att);
            }
            if (r.o > sec_end) return bad("MDAT overruns section");
            r.o = sec_end;
            continue;
        }
        if (std::memcmp(nm, "MDLA", 4) == 0) {
            r.o += 9;
            uint32_t sec_end = 0, clip_count = 0;
            if (!r.u32(sec_end) || !r.u32(clip_count)) return bad("truncated MDLA header");
            if (sec_end > size || sec_end < r.o || clip_count > 256) return bad("invalid MDLA header");
            for (uint32_t ci = 0; ci < clip_count; ci++) {
                MdlClip clip;
                uint32_t unk0 = 0, unk1 = 0, track_count = 0, extra_count = 0;
                if (!r.u32(clip.id) || !r.u32(unk0) || !r.cstr(clip.name) || !r.cstr(clip.mode) ||
                    !r.f32(clip.fps))
                    return bad("truncated animation clip");
                if (!r.u32(clip.frame_count) || !r.u32(unk1) || !r.u32(track_count))
                    return bad("truncated animation clip");
                if (!std::isfinite(clip.fps) || clip.fps < 0.0f || clip.frame_count > 20000 || track_count > 256)
                    return bad("invalid animation clip");
                if (clip.mode != "loop" && clip.mode != "mirror" && clip.mode != "single")
                    return bad("unknown animation mode");
                clip.bone_tracks.resize(track_count);
                for (uint32_t ti = 0; ti < track_count; ti++) {
                    uint32_t u = 0, blen = 0;
                    if (!r.u32(u) || !r.u32(blen)) return bad("truncated bone track");
                    if ((blen % 36u) != 0 || blen > 36u * 20001u) return bad("bad bone track size");
                    const size_t kf = blen / 36u;
                    clip.bone_tracks[ti].resize(kf);
                    for (size_t ki = 0; ki < kf; ki++) {
                        MdlKey &key = clip.bone_tracks[ti][ki];
                        for (int k = 0; k < 3; k++)
                            if (!r.f32(key.pos[k])) return bad("truncated keyframe");
                        for (int k = 0; k < 3; k++)
                            if (!r.f32(key.rot[k])) return bad("truncated keyframe");
                        for (int k = 0; k < 3; k++)
                            if (!r.f32(key.scale[k])) return bad("truncated keyframe");
                        for (int k = 0; k < 3; k++)
                            if (!std::isfinite(key.pos[k]) || !std::isfinite(key.rot[k]) ||
                                !std::isfinite(key.scale[k]))
                                return bad("non-finite keyframe");
                    }
                }
                if (!r.u32(extra_count) || extra_count > 256) return bad("truncated animation clip");
                clip.extra_tracks.resize(extra_count);
                for (uint32_t ei = 0; ei < extra_count; ei++) {
                    uint32_t u = 0, blen = 0;
                    if (!r.u32(u) || !r.u32(blen)) return bad("truncated extra track");
                    if ((blen % 4u) != 0 || blen > 4u * 20001u) return bad("bad extra track size");
                    const size_t nvals = blen / 4u;
                    clip.extra_tracks[ei].resize(nvals);
                    for (size_t vi = 0; vi < nvals; vi++)
                        if (!r.f32(clip.extra_tracks[ei][vi])) return bad("truncated extra track");
                }
                for (int k = 0; k < 30; k++) {
                    uint8_t tb = 0;
                    if (!r.u8(tb)) return bad("truncated animation trailer");
                }
                out.clips.push_back(std::move(clip));
            }
            if (r.o > sec_end) return bad("MDLA overruns section");
            r.o = sec_end;
            out.has_animation_section = true;
            continue;
        }
        break;
    }
    return true;
}
enum class LayerKind { Solid, Image, Particle, Puppet, Model };

/* ---- M3.1b timeline animation (clean-room keyframe playback from scene.json) ---- */
struct AnimKey {
    double frame = 0.0;
    double value = 0.0;
    double slope_in = 0.0;  /* arriving slope (back handle) */
    double slope_out = 0.0; /* leaving slope (front handle) */
};

struct Timeline {
    enum Mode { Loop = 0, Single = 1, Mirror = 2 };
    double fps = 30.0;
    double length = 1.0;   /* frames */
    int mode = Loop;
    bool wrap = false;     /* wraploop: join last key back to the first smoothly in loop mode */
    bool paused = false;   /* startpaused: holds frame 0 (no SceneScript to start it) */
    bool relative = false; /* values add to the property's base value rather than replace it */
    std::vector<AnimKey> ch[4]; /* c0..c3 */
    bool any() const {
        for (int i = 0; i < 4; i++)
            if (!ch[i].empty()) return true;
        return false;
    }
};

/* ---- M3.2h minimal SceneScript (JS subset) bound to layer properties ---- */
struct JsClosure;
struct ScriptValue {
    enum Type { Undef = 0, Num, Bool, Str, Arr, Builtin, Func, Obj } type = Undef;
    double num = 0.0;
    bool b = false;
    std::string s; /* string value, or builtin object name ("Math", "engine", "WEMath") */
    std::vector<ScriptValue> arr;
    std::shared_ptr<JsClosure> fn; /* M3.3d arrow / function expression closure */
    std::shared_ptr<std::map<std::string, ScriptValue>> obj; /* M3.3h plain object / Vec2..4 */
    static ScriptValue number(double v) {
        ScriptValue x;
        x.type = Num;
        x.num = v;
        return x;
    }
    static ScriptValue boolean(bool v) {
        ScriptValue x;
        x.type = Bool;
        x.b = v;
        return x;
    }
    static ScriptValue string(std::string v) {
        ScriptValue x;
        x.type = Str;
        x.s = std::move(v);
        return x;
    }
    static ScriptValue array(std::vector<ScriptValue> v) {
        ScriptValue x;
        x.type = Arr;
        x.arr = std::move(v);
        return x;
    }
    static ScriptValue builtin(std::string name) {
        ScriptValue x;
        x.type = Builtin;
        x.s = std::move(name);
        return x;
    }
    static ScriptValue function(std::shared_ptr<JsClosure> c) {
        ScriptValue x;
        x.type = Func;
        x.fn = std::move(c);
        return x;
    }
    static ScriptValue object(std::shared_ptr<std::map<std::string, ScriptValue>> m) {
        ScriptValue x;
        x.type = Obj;
        x.obj = std::move(m);
        return x;
    }
};
struct ScriptProgram;
/* M3.2p: per-layer runtime state for puppet animation layers driven from SceneScript. */
struct PuppetAnimRuntime {
    bool controlled = false; /* a script has driven this layer (mutators call this "custom" timing) */
    bool playing = true;
    double held_frame = 0.0; /* frame at play_t / while paused or stopped */
    double play_t = 0.0;     /* scene time when playback resumed or frame was set */
    bool has_rate = false, has_blend = false, has_visible = false;
    double rate = 1.0, blend = 1.0;
    bool visible = true;
    double fade_elapsed = 0.0; /* M3.2q: accumulated playback seconds for blendin/blendout */
    double fade_t = 0.0;       /* scene time at which fade_elapsed was last updated */
    StatemachineRuntime sm;    /* M3.2s state machine runtime (state-machine layers) */
};
struct PuppetAnimLayer;
/* M3.2l/m/p: runtime context for builtins (userProperties, thisLayer, thisScene, audio, anim layers). */
struct ScriptCtx {
    const std::map<std::string, ScriptValue> *user = nullptr;
    const std::map<std::string, ScriptValue> *layer = nullptr;
    const std::map<std::string, ScriptValue> *scene = nullptr;
    const std::array<double, 4> *audio = nullptr; /* M3.2m bass, mid, treble, level */
    std::vector<PuppetAnimRuntime> *anims = nullptr;          /* M3.2p thisLayer.getAnimationLayer(i) state */
    const std::vector<PuppetAnimLayer> *anim_defs = nullptr;  /* this layer's animationlayer definitions */
    const PuppetMesh *puppet = nullptr;                       /* this layer's puppet mesh (clips/bones) */
    /* M3.3b input + screen resolution (copied from FbScene per evaluation). */
    double input_sx = 0.0, input_sy = 0.0; /* cursorScreenPosition (output pixels) */
    double input_wx = 0.0, input_wy = 0.0; /* cursorWorldPosition (scene units) */
    bool input_left = false;               /* cursorLeftDown */
    double view_w = 0.0, view_h = 0.0;     /* engine.screenResolution */
    /* M3.3d cursor event argument (CursorEvent worldPosition / localPosition). */
    double ev_wx = 0.0, ev_wy = 0.0; /* worldPosition.x / y (z = 0) */
    double ev_lx = 0.0, ev_ly = 0.0; /* localPosition.x / y (0..size, from top-left) */
    /* M3.3f shared + localStorage access (owned by the current FbScene). */
    FbScene *fb = nullptr;
    int layer_index = -1; /* M3.3i: layer owning this script evaluation (engine.animate) */
};
struct ScriptPropBinding {
    std::string name;
    ScriptValue value;
    std::string user; /* optional project user-property key (overrides value at run time) */
};
/* M3.3d: pending engine.setTimeout / engine.setInterval callback (scene-clock seconds). */
struct ScriptTimer {
    int id = 0;
    double delay = 0.0; /* seconds */
    double due = 0.0;   /* scene time when the next callback is due */
    bool interval = false;
    bool active = true;
    ScriptValue callback;
};
/* M3.3k: imported user module instance (compiled program + its own runtime/globals/modules). */
struct ScriptRuntime;
struct ScriptModuleInst {
    std::shared_ptr<ScriptProgram> prog;
    std::shared_ptr<ScriptRuntime> rt;
};
/* M3.3c: persistent per-script module state (top-level globals + one-shot lifecycle events). */
struct ScriptRuntime {
    std::map<std::string, ScriptValue> globals;
    bool loaded = false;         /* top-level module statements executed */
    bool init_done = false;      /* init() executed */
    bool apply_user_done = false; /* applyUserProperties() executed with all user properties */
    bool failed = false;         /* a lifecycle/update error disabled this script */
    /* M3.3d timers. */
    std::vector<ScriptTimer> timers;
    int next_timer_id = 1;
    /* M3.3k imported project JS modules (alias -> module instance). */
    std::map<std::string, std::shared_ptr<ScriptModuleInst>> modules;
};

struct PropScript {
    std::shared_ptr<ScriptProgram> prog;
    std::shared_ptr<ScriptRuntime> rt; /* M3.3c persistent module state */
    std::vector<ScriptPropBinding> props;
    bool has() const { return prog != nullptr; }
};

/* M3.3i: engine.animate(thisLayer, property, [from,] to, options) tween state per layer. */
struct LayerTween {
    int id = 0;
    std::string prop; /* alpha | brightness | origin | color | scale */
    int comps = 1;
    double start[4] = {0, 0, 0, 0};
    double target[4] = {0, 0, 0, 0};
    double start_time = 0.0; /* seconds (scene clock at engine.animate call) */
    double delay = 0.0;
    double duration = 0.0;
    int easing = 0; /* 0 linear, 1 ease-in, 2 ease-out, 3 ease-in-out */
    bool stopped = false;
    bool complete_fired = false;
    bool cancel_fired = false;
    ScriptValue on_complete;
    ScriptValue on_cancel;
    ScriptRuntime *owner_rt = nullptr;
};

/* ---- M3.1c effect whitelist (native approximations, not WE shader parity) ----
 * Built-in stock effect names recognised by path (effects/<kind>/effect.json) or by the
 * project-local effect definition/material text. Parameters are read from every pass's
 * constantshadervalues with the editor's ui_editor_properties_* uniforms. */
enum class EffectKind { Tint = 0, Opacity = 1, Brightness = 2, Scroll = 3, Blur = 4, Hue = 5, Saturation = 6, Contrast = 7, Colorize = 8, Invert = 9, Vibrance = 10, Levels = 11, Sepia = 12, Temperature = 13, Posterize = 14, Threshold = 15, DirectionalBlur = 16, Glow = 17, Bloom = 18, Pixelate = 19, ChromaticAberration = 20, CustomShader = 21 };

constexpr double kBlurPxPerScale = 8.0;
constexpr int kMaxBlurRadiusPx = 64;

/* M3.2t: affine RGB color transform: out_i = clamp(m[i][0]*r + m[i][1]*g + m[i][2]*b + m[i][3]). */
struct ColorXf {
    double m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    bool identity = true;
};
/* M3.2u/v: non-affine per-pixel color stages applied after the affine matrix. */
struct ColorPost {
    double vibrance = 0.0; /* M3.2u: selective saturation boost (-1..4) */
    double posterize = 0.0; /* M3.2v: quantize levels 2..16 (0 = off) */
    bool threshold_on = false; /* M3.2v: hard luma threshold */
    bool bright_pass = false; /* M3.2y bloom bright-pass: zero pixels with luma < threshold */
    double threshold = 0.5;
};

struct ShaderFx;
struct LayerEffect {
    EffectKind kind = EffectKind::Tint;
    double r = 1.0, g = 1.0, b = 1.0;       /* Tint: color multiplier */
    double alpha = 1.0;                     /* Opacity: alpha multiplier */
    double brightness = 1.0;                /* Brightness: color multiplier */
    double scroll_x = 0.2, scroll_y = 0.2;  /* Scroll: UV speed per second */
    double repeat_x = 1.0, repeat_y = 1.0;  /* Scroll: UV repeat/scale */
    double blur_x = 1.0, blur_y = 1.0;      /* Blur: radius = scale * kBlurPxPerScale */
    /* M3.2t stock color effects */
    double hue = 0.0;                       /* Hue: rotation around gray axis, degrees */
    double saturation = 1.0;                /* Saturation: 0 gray, 1 unchanged */
    double contrast = 1.0;                  /* Contrast: 1 unchanged (pivot 0.5) */
    double colorize_r = 1.0, colorize_g = 1.0, colorize_b = 1.0; /* Colorize: target color */
    double colorize_amount = 1.0;           /* Colorize: blend toward color * luma */
    /* M3.2u stock color effects */
    double invert_amount = 1.0;             /* Invert: 0 unchanged, 1 full inversion */
    double vibrance = 0.0;                  /* Vibrance: selective saturation boost (-1..4) */
    double levels_black = 0.0, levels_white = 1.0; /* Levels: input black/white points */
    /* M3.2v stock color effects (constants only) */
    double sepia_amount = 1.0;              /* Sepia: blend toward the sepia matrix (0..1) */
    double temperature = 0.0;               /* Temperature: -1 cool .. +1 warm (R/B gains) */
    double tint_amount = 0.0;               /* Tint: -1 magenta .. +1 green (G gain vs R/B) */
    double posterize_levels = 4.0;          /* Posterize: quantization levels 2..16 */
    double threshold = 0.5;                 /* Threshold: luma cut 0..1 */
    /* M3.2w stock spatial effect */
    double dir_angle = 0.0;                 /* Directional Blur: degrees, 0 = +X */
    double dir_length = 1.0;               /* Directional Blur: length in scene units (radius px = length*8/2) */
    /* M3.2x glow (clean-room blur+additive approximation) */
    double glow_x = 1.0, glow_y = 1.0;     /* Glow: blur radius = scale * kBlurPxPerScale */
    double glow_intensity = 1.0;           /* Glow: additive intensity multiplier (0..8) */
    /* M3.2y bloom */
    double glow_threshold = 0.5;           /* Bloom: bright-pass luma threshold (0..1) */
    /* M3.2z pixelate */
    double pixel_x = 1.0, pixel_y = 1.0;   /* Pixelate: block size = round(scale * 8) pixels */
    /* M3.3a chromatic aberration */
    double chroma_strength = 0.0;          /* radial R/B shift factor (0..0.5 of pixel distance) */
    /* M3.4a/c clean-room custom post-effect shader chain (GLSL subset translated to HLSL + CPU eval) */
    std::vector<std::shared_ptr<ShaderFx>> shader_passes;
    /* M3.2b timelines on effect parameters (c0..) sampled at the scene clock */
    Timeline anim_color, anim_alpha, anim_brightness, anim_speed, anim_repeat, anim_blur;
    /* M3.2t timelines/scripts for the color effects */
    Timeline anim_hue, anim_saturation, anim_contrast, anim_colorize, anim_amount;
    Timeline anim_invert, anim_vibrance;
    /* M3.2j SceneScript-bound effect constants (applied after timelines) */
    PropScript sc_color, sc_alpha, sc_brightness, sc_speed, sc_repeat, sc_blur;
    PropScript sc_hue, sc_saturation, sc_contrast, sc_colorize, sc_amount;
    PropScript sc_invert, sc_vibrance;
};

/* ---- M3.1c particle subset (CPU simulation, native approximation) ---- */
struct ParticleRange {
    double lo = 0.0, hi = 0.0, exponent = 1.0;
};
struct ParticleVecRange {
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}, exponent = 1.0;
};
struct ParticleEmitter {
    int shape = 0; /* 0 boxrandom, 1 sphererandom */
    double rate = 5.0;
    double origin[3] = {0, 0, 0};
    double min[3] = {0, 0, 0}, max[3] = {0, 0, 0};
    double directions[3] = {1, 1, 0};
    double speed_min = 0.0, speed_max = 0.0;
    int burst = 0;
};
struct ParticleSpawn {
    ParticleRange life{1.0, 1.0, 1.0}, size{20.0, 20.0, 1.0}, alpha{1.0, 1.0, 1.0};
    ParticleRange rotation{0.0, 0.0, 1.0}, spin{0.0, 0.0, 1.0};
    ParticleVecRange color{{1, 1, 1}, {1, 1, 1}, 1.0};
    ParticleVecRange velocity{{0, 0, 0}, {0, 0, 0}, 1.0};
    /* M3.2f turbulentvelocityrandom initializer */
    bool has_turbulent = false;
    double turb_forward[3] = {0.0, 1.0, 0.0};
    double turb_offset = 0.0, turb_scale = 1.0, turb_timescale = 1.0;
    double turb_speed[2] = {100.0, 250.0};
    double turb_phase[2] = {0.0, 0.1};
};
struct ParticleControl {
    double offset[3] = {0.0, 0.0, 0.0};
    bool pointer = false; /* follows the cursor in WE; frame-blood uses its offset */
    bool unknown = false; /* unsupported flag bits -> operator refused */
};
struct ParticleOp {
    enum Kind {
        Movement = 0,
        AlphaFade,
        SizeChange,
        AlphaChange,
        ColorChange,
        OscillateAlpha,
        OscillateSize,
        OscillatePlace,
        Turbulence,
        ControlPointAttract
    };
    Kind kind = Movement;
    double gravity[3] = {0, 0, 0}, drag = 0.0;
    double fade_in = 0.5, fade_out = 0.5;
    double t0 = 0.0, t1 = 1.0;
    double start = 1.0, end = 0.0;
    double start3[3] = {1, 1, 1}, end3[3] = {1, 1, 1};
    /* M3.2e oscillators (per-particle picks via splitmix64 of the particle seed + op slot) */
    double frequency[2] = {0.0, 10.0};
    double phase[2] = {0.0, 6.28318530717958647692};
    double osc_scale[2] = {0.0, 1.0};
    double mask[3] = {1, 1, 0};
    double blend[4] = {0, 0, 1, 1}; /* blendinstart, blendinend, blendoutstart, blendoutend */
    /* M3.2f turbulence operator */
    double turb_scale = 0.01, turb_timescale = 1.0;
    double turb_speed[2] = {500.0, 1000.0};
    double turb_phase[2] = {0.0, 0.1};
    /* controlpointattract operator */
    int control = 0;
    double attract_origin[3] = {0.0, 0.0, 0.0};
    double attract_scale = 0.0, attract_threshold = 128.0;
};
struct ParticleHistSample {
    double x = 0.0, y = 0.0, t = 0.0;
};
struct ParticleAlive {
    double px = 0, py = 0, vx = 0, vy = 0;
    double age = 0, life = 1;
    double size = 20, alpha = 1;
    double r = 1, g = 1, b = 1;
    double rot = 0, spin = 0;
    int rand_frame = 0;
    uint64_t seed = 0; /* per-particle seed for oscillator hash picks */
    ParticleHistSample hist[32];
    int hist_count = 0;
    bool alive = false;
};
struct ParticleSystem;
struct ParticleChild {
    int tie = 0; /* 0 static, 1 eventfollow, 2 eventspawn, 3 eventdeath */
    double origin[3] = {0.0, 0.0, 0.0};
    double scale[3] = {1.0, 1.0, 1.0};
    double angles[3] = {0.0, 0.0, 0.0};
    std::shared_ptr<ParticleSystem> sys;
};
struct ParticleSystem {
    std::shared_ptr<Texture> tex;
    int max = 100;
    double warmup = 0.0;
    bool additive = false;
    bool opaque = false;
    bool world_space = false;
    bool animation_random = false;
    double sequence_mult = 1.0;
    double overbright = 1.0;
    /* M3.2g renderer: 0 = sprite facing the screen, 1 = spritetrail (velocity-stretched) */
    int renderer_kind = 0;
    double trail_length = 0.05, trail_min = 0.0, trail_max = 10.0;
    std::vector<ParticleEmitter> emitters;
    ParticleSpawn spawn;
    std::vector<ParticleOp> ops;
    std::vector<ParticleChild> children; /* M3.2k child systems (static / event ties) */
    bool suppress_emission = false;      /* event-tied child: only parent events emit */
    const ScriptCtx *script_ctx = nullptr; /* M3.2l transient script context during family step */
    const std::map<std::string, ScriptValue> *user_props = nullptr; /* M3.2l script context (scene) */
    std::array<ParticleControl, 8> controls;
    uint64_t noise_seed = 0x243f6a8885a308d3ull; /* noise for turbulence and turbulent spawns */
    /* M3.2j instanceoverride base factors + SceneScript bindings (evaluated per spawn/step) */
    double ov_count = 1.0, ov_rate = 1.0, ov_lifetime = 1.0, ov_size = 1.0, ov_alpha = 1.0, ov_speed = 1.0;
    double ov_color[3] = {1.0, 1.0, 1.0};
    PropScript sc_ov_count, sc_ov_rate, sc_ov_lifetime, sc_ov_size, sc_ov_alpha, sc_ov_speed, sc_ov_color;
    bool has_override_script() const {
        return sc_ov_count.has() || sc_ov_rate.has() || sc_ov_lifetime.has() || sc_ov_size.has() ||
               sc_ov_alpha.has() || sc_ov_speed.has() || sc_ov_color.has();
    }

    /* runtime (reset when scene time jumps backwards) */
    bool started = false;
    bool burst_done = false;
    uint64_t rng = 0x243f6a8885a308d3ull;
    double sim_time = 0.0;
    double script_now = 0.0; /* scene time for scripted overrides (set by advance) */
    double sim_clock = 0.0; /* seconds simulated since reset (incl. warmup), for turbulence */
    std::vector<ParticleAlive> parts;
    std::vector<double> emit_acc;
};


/* ---- M3.2o puppet animation layers (scene.json animationlayers) + pose evaluation ---- */
static bool fb_tl_eval(const Timeline &tl, const double *base, double *out, int n, double time_s);
struct PuppetAnimLayer {
    uint32_t animation = 0;
    double rate = 1.0, blend = 1.0;
    bool additive = false, visible = true;
    bool rate_anim = false, blend_anim = false;
    Timeline tl_rate, tl_blend;
    /* M3.2q: automatic smooth blend-in / blend-out fades (seconds, measured in scene/playback time). */
    bool blendin = false, blendout = false;
    double blendtime = 0.5;
    std::string statemachine; /* M3.2s: model state machine name (instead of a clip animation id) */
    std::string name;
};

/* M3.2p: animation layer runtime helpers shared by pose evaluation and SceneScript. */
static const MdlClip *fb_anim_clip(const PuppetMesh &mesh, const PuppetAnimLayer &def) {
    for (const MdlClip &c : mesh.clips)
        if (c.id == def.animation) return &c;
    return nullptr;
}
/* Wraps a raw frame into the clip's domain: loop [0,fc), mirror [0,fc], single clamped [0,fc]. */
static double fb_anim_wrap_frame(const MdlClip &clip, double raw) {
    const double fc = (double)clip.frame_count;
    if (!(fc > 0.0)) return 0.0;
    if (clip.mode == "loop") {
        double f = std::fmod(raw, fc);
        if (f < 0.0) f += fc;
        return f;
    }
    if (clip.mode == "mirror") {
        double m = std::fmod(raw, 2.0 * fc);
        if (m < 0.0) m += 2.0 * fc;
        return m <= fc ? m : 2.0 * fc - m;
    }
    return std::clamp(raw, 0.0, fc);
}
static double fb_anim_rate_at(const PuppetAnimLayer &def, const PuppetAnimRuntime *rt, double t) {
    if (rt && rt->controlled && rt->has_rate) return rt->rate;
    if (def.rate_anim) {
        double b[1] = {def.rate};
        double v[1] = {0};
        if (fb_tl_eval(def.tl_rate, b, v, 1, t)) return v[0];
    }
    return def.rate;
}
static double fb_anim_blend_at(const PuppetAnimLayer &def, const PuppetAnimRuntime *rt, double t) {
    if (rt && rt->controlled && rt->has_blend) return rt->blend;
    if (def.blend_anim) {
        double b[1] = {def.blend};
        double v[1] = {0};
        if (fb_tl_eval(def.tl_blend, b, v, 1, t)) return v[0];
    }
    return def.blend;
}
static bool fb_anim_visible_at(const PuppetAnimLayer &def, const PuppetAnimRuntime *rt) {
    if (rt && rt->controlled && rt->has_visible) return rt->visible;
    return def.visible;
}
/* M3.2q: accumulated fade clock. Stateless layers use scene time since start; script-controlled
 * layers accumulate wall time only while playing (paused layers hold their fade progress). */
static double fb_anim_elapsed_at(const PuppetAnimLayer &def, const PuppetAnimRuntime *rt, double t) {
    (void)def;
    if (rt && rt->controlled)
        return rt->playing ? rt->fade_elapsed + std::max(0.0, t - rt->fade_t) : rt->fade_elapsed;
    return t;
}
/* Effective layer weight: blend clamped [0,1] times linear blend-in (elapsed / blendtime) and,
 * for single-mode clips with blendout, linear blend-out over the last blendtime seconds. */
static double fb_anim_fade_weight(const PuppetAnimLayer &def, const MdlClip &clip, const PuppetAnimRuntime *rt,
                                  double t, double blend) {
    double w = std::clamp(blend, 0.0, 1.0);
    if (!(w > 0.0)) return 0.0;
    const double bt = def.blendtime;
    if (bt > 0.0 && (def.blendin || def.blendout)) {
        const double el = fb_anim_elapsed_at(def, rt, t);
        if (def.blendin) w *= std::clamp(el / bt, 0.0, 1.0);
        if (def.blendout && clip.mode == "single") {
            const double fps = (double)clip.fps;
            const double dur = fps > 0.0 ? (double)clip.frame_count / fps : 0.0;
            w *= std::clamp((dur - el) / bt, 0.0, 1.0);
        }
    }
    return std::clamp(w, 0.0, 1.0);
}
/* Current clip frame of an animation layer: script-controlled layers integrate from the
 * held frame / play_t with the effective rate; others stay stateless (t * rate * fps). */
static double fb_anim_layer_frame(const PuppetMesh &mesh, const PuppetAnimLayer &def, const PuppetAnimRuntime *rt,
                                  double t) {
    const MdlClip *clip = fb_anim_clip(mesh, def);
    if (!clip) return 0.0;
    const double fc = (double)clip->frame_count;
    const double rate = fb_anim_rate_at(def, rt, t);
    const double fps = (double)clip->fps;
    if (rt && rt->controlled) {
        if (rt->playing) return fb_anim_wrap_frame(*clip, rt->held_frame + (t - rt->play_t) * rate * fps);
        return std::clamp(rt->held_frame, 0.0, std::max(fc, 0.0));
    }
    return fb_anim_wrap_frame(*clip, t * rate * fps);
}
/* First script control of a layer: capture the current stateless frame as the held frame. */
static void fb_anim_runtime_init(const PuppetMesh &mesh, const PuppetAnimLayer &def, PuppetAnimRuntime &rt, double t) {
    if (rt.controlled) return;
    rt.controlled = true;
    rt.playing = true;
    rt.play_t = t;
    rt.fade_elapsed = 0.0;
    rt.fade_t = t;
    rt.held_frame = fb_anim_layer_frame(mesh, def, nullptr, t);
}

/* Script builtin name for thisLayer.getAnimationLayer(idx) results ("animLayer:<idx>"). */
static int fb_anim_obj_index(const std::string &s) {
    static const char kPrefix[] = "animLayer:";
    const size_t k = sizeof(kPrefix) - 1;
    if (s.size() <= k || s.compare(0, k, kPrefix) != 0) return -1;
    int v = 0;
    for (size_t i = k; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
        if (v > 1000000) return -1;
    }
    return v;
}

/* ---- M3.2s: clean-room state machines + 1D blend animations (model JSON "statemachines") ---- */
static const MdlClip *fb_sm_clip(const PuppetMesh &mesh, uint32_t id) {
    for (const MdlClip &c : mesh.clips)
        if (c.id == id) return &c;
    return nullptr;
}
static const SmState *fb_sm_state(const SmDef &sm, const std::string &name) {
    for (const SmState &s : sm.states)
        if (s.name == name) return &s;
    return nullptr;
}
static const SmParameter *fb_sm_param(const SmDef &sm, const std::string &name) {
    for (const SmParameter &p : sm.params)
        if (p.name == name) return &p;
    return nullptr;
}
static const SmTransition *fb_sm_transition(const SmDef &sm, const std::string &from, const std::string &on) {
    for (const SmTransition &tr : sm.transitions)
        if (tr.from == from && tr.on == on) return &tr;
    return nullptr;
}
static MdlKey fb_clip_key(const PuppetMesh &mesh, const MdlClip &clip, double f, size_t bi) {
    MdlKey k;
    if (bi < clip.bone_tracks.size() && !clip.bone_tracks[bi].empty()) {
        const std::vector<MdlKey> &tr = clip.bone_tracks[bi];
        const int f0 = (int)std::floor(f);
        const double frac = f - (double)f0;
        const size_t a = std::min((size_t)std::max(f0, 0), tr.size() - 1);
        const size_t b = std::min(a + 1, tr.size() - 1);
        for (int kk = 0; kk < 3; kk++) {
            k.pos[kk] = (float)((1.0 - frac) * tr[a].pos[kk] + frac * tr[b].pos[kk]);
            k.rot[kk] = (float)((1.0 - frac) * tr[a].rot[kk] + frac * tr[b].rot[kk]);
            k.scale[kk] = (float)((1.0 - frac) * tr[a].scale[kk] + frac * tr[b].scale[kk]);
        }
    } else {
        for (int kk = 0; kk < 3; kk++) {
            k.pos[kk] = (float)mesh.bones[bi].base_pos[kk];
            k.rot[kk] = (float)mesh.bones[bi].base_rot[kk];
            k.scale[kk] = (float)mesh.bones[bi].base_scale[kk];
        }
    }
    return k;
}
/* Samples a clip at state playback time (seconds): loop wraps over frame_count, else clamps. */
static bool fb_sm_clip_pose(const PuppetMesh &mesh, const MdlClip &clip, double time_s, double rate, bool loop,
                            std::vector<MdlKey> &keys) {
    const double fc = (double)clip.frame_count;
    double f = 0.0;
    const double raw = time_s * rate * (double)clip.fps;
    if (fc > 0.0) {
        if (loop) {
            f = std::fmod(raw, fc);
            if (f < 0.0) f += fc;
        } else {
            f = std::clamp(raw, 0.0, fc);
        }
    }
    keys.resize(mesh.bones.size());
    for (size_t bi = 0; bi < mesh.bones.size(); bi++) keys[bi] = fb_clip_key(mesh, clip, f, bi);
    return true;
}
static double fb_sm_state_duration(const PuppetMesh &mesh, const SmDef &sm, const SmState &st) {
    double best = 0.0;
    if (!st.blend.empty()) {
        auto it = sm.blends.find(st.blend);
        if (it == sm.blends.end()) return 0.0;
        for (const SmSample &smp : it->second.samples) {
            const MdlClip *c = fb_sm_clip(mesh, smp.animation);
            if (c && c->fps > 0.0f) best = std::max(best, (double)c->frame_count / (double)c->fps);
        }
    } else if (const MdlClip *c = fb_sm_clip(mesh, st.animation)) {
        if (c->fps > 0.0f) best = (double)c->frame_count / (double)c->fps;
    }
    return best;
}
/* State pose: plain clip or 1D blend animation weighted by a blend parameter between thresholds. */
static bool fb_sm_eval_state(const PuppetMesh &mesh, const SmDef &sm, const SmState &st, double time_s, double rate,
                             const std::map<std::string, double> &params, std::vector<MdlKey> &keys) {
    if (st.blend.empty()) {
        const MdlClip *clip = fb_sm_clip(mesh, st.animation);
        if (!clip) return false;
        return fb_sm_clip_pose(mesh, *clip, time_s, rate * st.rate, st.loop, keys);
    }
    auto bit = sm.blends.find(st.blend);
    if (bit == sm.blends.end()) return false;
    const SmBlendAnim &ba = bit->second;
    if (ba.samples.empty()) return false;
    double pv = 0.0;
    const SmParameter *pd = fb_sm_param(sm, ba.parameter);
    auto pit = params.find(ba.parameter);
    if (pit != params.end()) pv = pit->second;
    else if (pd) pv = pd->def;
    if (pd) pv = std::clamp(pv, pd->min, pd->max);
    std::vector<SmSample> ss = ba.samples;
    std::sort(ss.begin(), ss.end(), [](const SmSample &a, const SmSample &b) { return a.threshold < b.threshold; });
    auto pose_of = [&](const SmSample &s, std::vector<MdlKey> &k) -> bool {
        const MdlClip *c = fb_sm_clip(mesh, s.animation);
        return c && fb_sm_clip_pose(mesh, *c, time_s, rate * st.rate, st.loop, k);
    };
    if (pv <= ss.front().threshold) return pose_of(ss.front(), keys);
    if (pv >= ss.back().threshold) return pose_of(ss.back(), keys);
    size_t i = 0;
    while (i + 1 < ss.size() && !(pv <= ss[i + 1].threshold)) i++;
    if (i + 1 >= ss.size()) return pose_of(ss.back(), keys);
    const double t0 = ss[i].threshold, t1 = ss[i + 1].threshold;
    const double u = (t1 > t0) ? std::clamp((pv - t0) / (t1 - t0), 0.0, 1.0) : 0.0;
    std::vector<MdlKey> ka, kb;
    if (!pose_of(ss[i], ka) || !pose_of(ss[i + 1], kb)) return false;
    keys = ka;
    for (size_t bi = 0; bi < keys.size() && bi < kb.size(); bi++) {
        for (int kk = 0; kk < 3; kk++) {
            keys[bi].pos[kk] = (float)((1.0 - u) * ka[bi].pos[kk] + u * kb[bi].pos[kk]);
            keys[bi].rot[kk] = (float)((1.0 - u) * ka[bi].rot[kk] + u * kb[bi].rot[kk]);
            keys[bi].scale[kk] = (float)((1.0 - u) * ka[bi].scale[kk] + u * kb[bi].scale[kk]);
        }
    }
    return true;
}
static void fb_sm_init(const PuppetMesh &mesh, const SmDef &sm, StatemachineRuntime &st, double t) {
    st = StatemachineRuntime();
    st.active = true;
    st.last_t = t;
    for (const SmParameter &p : sm.params) st.params[p.name] = p.def;
    std::string entry;
    for (const SmTarget &tg : sm.targets)
        if (tg.name == sm.initial) {
            entry = tg.entry;
            break;
        }
    if (entry.empty() && !sm.targets.empty()) entry = sm.targets[0].entry;
    if (entry.empty() && !sm.states.empty()) entry = sm.states[0].name;
    st.current = entry;
}
/* Advances the state clock and follows a completion transition when a non-looping state ends. */
static void fb_sm_advance(const PuppetMesh &mesh, const SmDef &sm, StatemachineRuntime &st, bool playing, double t) {
    if (!st.active) fb_sm_init(mesh, sm, st, t);
    double dt = t - st.last_t;
    if (dt < 0.0) dt = 0.0;
    st.last_t = t;
    if (playing) {
        st.state_time += dt;
        if (st.transitioning) st.blend_elapsed += dt;
    }
    const SmState *cur = fb_sm_state(sm, st.current);
    if (!cur) return;
    if (!cur->loop && !st.transitioning) {
        const double rate = cur->rate > 1e-9 ? cur->rate : 1.0;
        const double dur = fb_sm_state_duration(mesh, sm, *cur) / rate;
        if (st.state_time >= dur - 1e-9) {
            if (const SmTransition *tr = fb_sm_transition(sm, st.current, "complete")) {
                st.from_state = st.current;
                st.from_time = st.state_time;
                st.current = tr->to;
                st.state_time = 0.0;
                st.transitioning = tr->blend > 1e-9;
                st.blend_elapsed = 0.0;
                st.blend_dur = tr->blend;
            }
        }
    }
}
/* Evaluates a state-machine animation layer into per-bone keyframes (transition crossfade included). */
static bool fb_sm_eval_layer(const PuppetMesh &mesh, const PuppetAnimLayer &al, PuppetAnimRuntime &rt, double t,
                             std::vector<MdlKey> &keys) {
    auto it = mesh.state_machines.find(al.statemachine);
    if (it == mesh.state_machines.end()) return false;
    const SmDef &sm = it->second;
    StatemachineRuntime &st = rt.sm;
    fb_sm_advance(mesh, sm, st, rt.playing, t);
    const SmState *cur = fb_sm_state(sm, st.current);
    if (!cur) return false;
    const double layer_rate = fb_anim_rate_at(al, &rt, t);
    if (!fb_sm_eval_state(mesh, sm, *cur, st.state_time, layer_rate, st.params, keys)) return false;
    if (st.transitioning && st.blend_dur > 0.0) {
        const double u = std::clamp(st.blend_elapsed / st.blend_dur, 0.0, 1.0);
        if (u >= 1.0) {
            st.transitioning = false;
        } else if (const SmState *from = fb_sm_state(sm, st.from_state)) {
            std::vector<MdlKey> fk;
            if (fb_sm_eval_state(mesh, sm, *from, st.from_time, layer_rate, st.params, fk) &&
                fk.size() == keys.size()) {
                for (size_t i = 0; i < keys.size(); i++) {
                    for (int kk = 0; kk < 3; kk++) {
                        keys[i].pos[kk] = (float)(fk[i].pos[kk] * (1.0 - u) + keys[i].pos[kk] * u);
                        keys[i].rot[kk] = (float)(fk[i].rot[kk] * (1.0 - u) + keys[i].rot[kk] * u);
                        keys[i].scale[kk] = (float)(fk[i].scale[kk] * (1.0 - u) + keys[i].scale[kk] * u);
                    }
                }
            }
        }
    }
    return true;
}
/* Ensures the state machine runtime is initialized and advanced to `now` (script entry points). */
static StatemachineRuntime *fb_sm_script_state(const PuppetMesh &mesh, const PuppetAnimLayer &al, PuppetAnimRuntime &rt,
                                               double now) {
    if (al.statemachine.empty()) return nullptr;
    auto it = mesh.state_machines.find(al.statemachine);
    if (it == mesh.state_machines.end()) return nullptr;
    fb_sm_advance(mesh, it->second, rt.sm, rt.playing, now);
    return &rt.sm;
}

/* Evaluates the layer's visible animation clips on top of the mesh's base (default) pose:
 * loop/mirror/single wrap, linear bone keyframe interpolation, override layers lerp the
 * current pose toward the keyframe, additive layers add (keyframe - base) * blend.
 * Script-controlled layers (rt) use their held frame / playback clock. Returns per-bone
 * world matrices and skinned local vertices. */
static std::shared_ptr<PuppetPose> fb_puppet_eval_pose(const PuppetMesh &mesh,
                                                       const std::vector<PuppetAnimLayer> &layers,
                                                       const std::vector<PuppetAnimRuntime> *runtime, double t) {
    const size_t nb = mesh.bones.size();
    auto pose = std::make_shared<PuppetPose>();
    pose->bone_world.resize(nb);
    const size_t nv = mesh.verts.size();
    pose->vx.resize(nv);
    pose->vy.resize(nv);
    const size_t nc = mesh.channels.size();
    pose->ch_vx.resize(nc);
    pose->ch_vy.resize(nc);
    pose->ch_weight.assign(nc, 0.0);
    for (size_t ci = 0; ci < nc; ci++) {
        const size_t cnv = mesh.channels[ci].verts.size();
        pose->ch_vx[ci].resize(cnv);
        pose->ch_vy[ci].resize(cnv);
    }
    if (nb == 0) {
        for (size_t i = 0; i < nv; i++) {
            pose->vx[i] = mesh.verts[i].x;
            pose->vy[i] = mesh.verts[i].y;
        }
        for (size_t ci = 0; ci < nc; ci++) {
            for (size_t i = 0; i < mesh.channels[ci].verts.size(); i++) {
                pose->ch_vx[ci][i] = mesh.channels[ci].verts[i].x;
                pose->ch_vy[ci][i] = mesh.channels[ci].verts[i].y;
            }
        }
        return pose;
    }
    std::vector<std::array<double, 3>> pos(nb), rot(nb), scl(nb);
    for (size_t bi = 0; bi < nb; bi++) {
        for (int k = 0; k < 3; k++) {
            pos[bi][k] = mesh.bones[bi].base_pos[k];
            rot[bi][k] = mesh.bones[bi].base_rot[k];
            scl[bi][k] = mesh.bones[bi].base_scale[k];
        }
    }
    for (size_t li = 0; li < layers.size(); li++) {
        const PuppetAnimLayer &al = layers[li];
        PuppetAnimRuntime *rt =
            (runtime && li < runtime->size()) ? const_cast<PuppetAnimRuntime *>(&(*runtime)[li]) : nullptr;
        if (!fb_anim_visible_at(al, rt)) continue;
        const double blend = fb_anim_blend_at(al, rt, t);
        if (!std::isfinite(blend)) continue;
        std::vector<MdlKey> keys(nb);
        const MdlClip *clip = nullptr;
        double f = 0.0;
        int f0 = 0;
        double frac = 0.0;
        double w = 0.0;
        if (!al.statemachine.empty()) {
            if (!rt) continue;
            w = std::clamp(blend, 0.0, 1.0);
            if (w <= 0.0) continue;
            if (!fb_sm_eval_layer(mesh, al, *rt, t, keys)) continue;
        } else {
            clip = fb_anim_clip(mesh, al);
            if (!clip) continue;
            w = fb_anim_fade_weight(al, *clip, rt, t, blend);
            if (w <= 0.0) continue;
            f = fb_anim_layer_frame(mesh, al, rt, t);
            f0 = (int)std::floor(f);
            frac = f - (double)f0;
            for (size_t bi = 0; bi < nb; bi++) keys[bi] = fb_clip_key(mesh, *clip, f, bi);
        }
        for (size_t bi = 0; bi < nb; bi++) {
            const MdlKey &k = keys[bi];
            if (al.additive) {
                for (int kk = 0; kk < 3; kk++) {
                    pos[bi][kk] += ((double)k.pos[kk] - mesh.bones[bi].base_pos[kk]) * w;
                    rot[bi][kk] += ((double)k.rot[kk] - mesh.bones[bi].base_rot[kk]) * w;
                    scl[bi][kk] += ((double)k.scale[kk] - mesh.bones[bi].base_scale[kk]) * w;
                }
            } else {
                for (int kk = 0; kk < 3; kk++) {
                    pos[bi][kk] += ((double)k.pos[kk] - pos[bi][kk]) * w;
                    rot[bi][kk] += ((double)k.rot[kk] - rot[bi][kk]) * w;
                    scl[bi][kk] += ((double)k.scale[kk] - scl[bi][kk]) * w;
                }
            }
        }
        /* M3.2r: blend-overlay channel weights from this clip's extra scalar tracks. */
        if (clip) {
            for (size_t ci = 0; ci < nc; ci++) {
                if (ci >= clip->extra_tracks.size()) continue;
                const std::vector<float> &tr = clip->extra_tracks[ci];
                if (tr.empty()) continue;
                const size_t a = std::min((size_t)std::max(f0, 0), tr.size() - 1);
                const size_t b = std::min(a + 1, tr.size() - 1);
                const double val = (1.0 - frac) * (double)tr[a] + frac * (double)tr[b];
                if (al.additive)
                    pose->ch_weight[ci] += val * w;
                else
                    pose->ch_weight[ci] += (val - pose->ch_weight[ci]) * w;
            }
        }
    }    std::vector<Mat4> loc(nb);
    for (size_t bi = 0; bi < nb; bi++) loc[bi] = fb_m4_trs(pos[bi].data(), rot[bi].data(), scl[bi].data());
    std::vector<char> done(nb, 0);
    auto resolve = [&](auto &&self, int i, int depth) -> bool {
        if (i < 0 || (size_t)i >= nb || depth > 128) return false;
        if (done[(size_t)i]) return true;
        const int p = mesh.bones[(size_t)i].parent;
        if (p < 0) {
            pose->bone_world[(size_t)i] = loc[(size_t)i];
        } else {
            if (!self(self, p, depth + 1)) return false;
            pose->bone_world[(size_t)i] = fb_m4_mul(pose->bone_world[(size_t)p], loc[(size_t)i]);
        }
        done[(size_t)i] = 1;
        return true;
    };
    for (size_t bi = 0; bi < nb; bi++) {
        if (!resolve(resolve, (int)bi, 0)) pose->bone_world[bi] = loc[bi];
    }
    std::vector<Mat4> skin(nb);
    for (size_t bi = 0; bi < nb; bi++) skin[bi] = fb_m4_mul(pose->bone_world[bi], mesh.bones[bi].inv_bind);
    for (size_t vi = 0; vi < nv; vi++) {
        const PuppetVertex &v = mesh.verts[vi];
        double sx = 0.0, sy = 0.0, sw = 0.0;
        if (v.skinned) {
            for (int k = 0; k < 4; k++) {
                const double wk = (double)v.weight[k];
                if (wk == 0.0) continue;
                const int bi = v.bone[k];
                if (bi < 0 || (size_t)bi >= nb) continue;
                const Mat4 &M = skin[(size_t)bi];
                sx += wk * (M.m[0] * v.ox + M.m[4] * v.oy + M.m[12]);
                sy += wk * (M.m[1] * v.ox + M.m[5] * v.oy + M.m[13]);
                sw += wk;
            }
        }
        if (sw > 1e-9) {
            pose->vx[vi] = (float)(sx / sw);
            pose->vy[vi] = (float)(sy / sw);
        } else {
            pose->vx[vi] = v.x;
            pose->vy[vi] = v.y;
        }
    }
    /* M3.2r: skin channel submesh vertices with the same bone matrices. */
    for (size_t ci = 0; ci < nc; ci++) {
        const PuppetChannelMesh &ch = mesh.channels[ci];
        for (size_t vi = 0; vi < ch.verts.size(); vi++) {
            const PuppetChannelVert &v = ch.verts[vi];
            double sx = 0.0, sy = 0.0, sw = 0.0;
            if (v.skinned) {
                for (int k = 0; k < 4; k++) {
                    const double wk = (double)v.weight[k];
                    if (wk == 0.0) continue;
                    const int bi = v.bone[k];
                    if (bi < 0 || (size_t)bi >= nb) continue;
                    const Mat4 &M = skin[(size_t)bi];
                    sx += wk * (M.m[0] * v.ox + M.m[4] * v.oy + M.m[12]);
                    sy += wk * (M.m[1] * v.ox + M.m[5] * v.oy + M.m[13]);
                    sw += wk;
                }
            }
            if (sw > 1e-9) {
                pose->ch_vx[ci][vi] = (float)(sx / sw);
                pose->ch_vy[ci][vi] = (float)(sy / sw);
            } else {
                pose->ch_vx[ci][vi] = v.x;
                pose->ch_vy[ci][vi] = v.y;
            }
        }
        pose->ch_weight[ci] = std::clamp(pose->ch_weight[ci], 0.0, 1.0);
    }
    return pose;
}

/* 4x4 affine (2D puppet bone/attachment transform) -> 2D layer matrix. */
static Mat2 fb_puppet_mat2(const Mat4 &m) {
    Mat2 r;
    r.a = m.m[0];
    r.b = m.m[4];
    r.c = m.m[1];
    r.d = m.m[5];
    r.tx = m.m[12];
    r.ty = m.m[13];
    return r;
}

/* M3.5a/b: 3D model (clean-room multi-part OBJ subset; flat or per-vertex-normal lighting). */
struct Model3D {
    struct Tri {
        double pos[3][3]; /* 3 vertices xyz in part space */
        double uv[3][2];
        double nrm[3][3]; /* M3.5b: per-vertex normals in part space (unit) when has_n */
        bool has_n = false;
    };
    struct Part {
        std::vector<Tri> tris;
        std::shared_ptr<Texture> tex; /* optional diffuse texture (null = white) */
        double color[3] = {1.0, 1.0, 1.0};
        double light[3] = {0.4, 0.7, -0.6}; /* direction toward the directional light (world space) */
        double ambient = 0.25;
        /* M3.5b: per-part TRS applied before the layer transform. */
        double pos[3] = {0.0, 0.0, 0.0};
        double scale[3] = {1.0, 1.0, 1.0};
        double rot[3] = {0.0, 0.0, 0.0};
    };
    std::vector<Part> parts;
};

struct Layer {
    LayerKind kind = LayerKind::Solid;
    std::string label;
    bool has_id = false;
    long long id = 0;
    bool has_parent = false;
    long long parent_id = 0;
    int parent_idx = -1;   /* resolved parent layer index, -1 none */
    double lx = 0, ly = 0; /* origin in scene units */
    double sx = 1, sy = 1;
    double angle = 0;      /* z rotation, radians */
    double w = 0, h = 0;   /* box size in scene units */
    double alpha = 1;
    double cr = 1, cg = 1, cb = 1; /* raw object color (brightness applied at draw) */
    double brightness = 1.0;
    double parallax_x = 0, parallax_y = 0; /* parallaxDepth, scene-unit factor per cursor */
    bool skip = false;                     /* invalid transform detected at open */
    bool sprite = false;                   /* play texture TEXS frames (SPRITESHEET combo) */
    Timeline anim_origin, anim_scale, anim_angles, anim_color, anim_alpha, anim_brightness;
    /* M3.2h script-bound property values (evaluated per frame after timelines) */
    PropScript sc_origin, sc_scale, sc_angles, sc_color, sc_alpha, sc_brightness, sc_visible;
    bool visible_default = true;
    std::vector<LayerEffect> effects;      /* whitelisted visible effects, in list order */
    std::shared_ptr<ParticleSystem> particle; /* M3.1c particle layer (kind == Particle) */
    std::shared_ptr<PuppetMesh> puppet;       /* M3.2n .mdl puppet warp mesh (kind == Puppet) */
    std::vector<PuppetAnimLayer> puppet_layers; /* M3.2o animationlayers (puppet only) */
    std::shared_ptr<const PuppetPose> pose;     /* M3.2o per-frame pose when animated */
    std::string attach_name;                    /* M3.2o scene "attachment" (child of a puppet) */
    int attach_bone = -1;                       /* resolved attachment bone in the parent puppet */
    Mat4 attach_local;                          /* resolved attachment local matrix */
    std::shared_ptr<Texture> tex;
    /* M3.5a 3D model layer: static TRS (origin/scale/angles xyz) + mesh/material. */
    std::shared_ptr<Model3D> model3d;
    double m3_pos[3] = {0.0, 0.0, 0.0};
    double m3_scale[3] = {1.0, 1.0, 1.0};
    double m3_rot[3] = {0.0, 0.0, 0.0};
    Mat2 local;
    Mat2 world;
    int state = 0; /* 0 unvisited, 1 visiting, 2 done */
};

struct TexCache {
    const Vfs *vfs = nullptr;
    std::map<std::string, std::shared_ptr<Texture>> ok;
    std::map<std::string, std::string> bad;
};

} // namespace

struct FbGpu;
struct FbAudioCapture {
    std::thread thread;
    std::atomic<bool> stop{false};
};

/* Cached decoded scene state; composited on demand with a cursor parallax offset. */
struct FbScene {
    double ortho_w = 1920.0, ortho_h = 1080.0;
    double clear_r = 0.0, clear_g = 0.0, clear_b = 0.0;
    double cam_amount = kDefaultCameraParallaxAmount;
    double cam_delay = kDefaultCameraParallaxDelay;
    double cam_mouse = kDefaultCameraParallaxMouseInfluence;
    std::map<std::string, ScriptValue> user_props; /* project.json general.properties defaults (M3.2l) */
    std::vector<Layer> layers;
    std::vector<float> canvas; /* reusable scratch buffer (npix * 4 floats) */
    std::vector<float> blur_a, blur_b; /* M3.1c blur-layer scratch (allocated only for blur scenes) */
    double smooth_x = 0.0, smooth_y = 0.0;
    bool have_smooth = false;
    double last_ms = 0.0;
    double anim_time = 0.0; /* M3.1b playback clock in seconds (timelines and sprite frames) */
    bool animated = false;  /* any timeline animation or sprite layer present (eval per frame) */
    bool dynamic = false;   /* plays with time: a sprite or a non-paused timeline (host presents) */
    bool has_blur = false;  /* a layer uses the blur effect (CPU compositor; GPU prepare refuses) */
    std::vector<Layer> eval_layers; /* per-frame evaluated layers when animated */
    std::vector<int> order;         /* layer indices parent-before-child */
    /* M3.2p: per-layer runtime state for SceneScript-controlled puppet animation layers. */
    std::vector<std::vector<PuppetAnimRuntime>> anim_runtime;
    double anim_rt_time = -1.0; /* last scene time evaluated (backwards time resets runtime) */
    FbGpu *gpu = nullptr; /* M3.1a D3D11 state, created lazily by fb_win_scene_gpu_prepare */
    /* M3.2m audio reactivity: bands analyzed from WASAPI loopback (or fed PCM), read by scripts. */
    std::atomic<float> audio_bands[4] = {}; /* 0 bass, 1 mid, 2 treble, 3 level */
    mutable std::array<double, 4> audio_view = {0.0, 0.0, 0.0, 0.0};
    /* M3.3b SceneScript input (input.*) + view size (engine.screenResolution). */
    double input_screen_x = 0.0, input_screen_y = 0.0; /* cursor in output pixels from wallpaper top-left */
    bool input_left_down = false;
    double input_world_x = 0.0, input_world_y = 0.0;   /* cursor in scene units (derived per compose/draw) */
    double view_w = 0.0, view_h = 0.0;                  /* last output size in pixels */
    /* M3.3d cursor events (cursorDown/cursorUp/cursorClick) + event argument state. */
    bool has_cursor_events = false; /* any layer script exports a cursor event handler */
    bool prev_left_down = false;    /* left button state at the previous compose/draw */
    int cursor_press_layer = -1;    /* layer index captured at button press (-1 = none) */
    int cursor_hover_layer = -1;    /* layer index currently hovered (cursorEnter/Leave/Move) */
    double cursor_prev_wx = 0.0, cursor_prev_wy = 0.0; /* last cursor world position */
    bool cursor_have_prev = false;  /* cursor_prev_* is valid */
    double ev_wx = 0.0, ev_wy = 0.0, ev_lx = 0.0, ev_ly = 0.0; /* CursorEvent values */
    /* M3.3i engine.animate tweens per layer (mutable: updated from script evaluation). */
    mutable std::vector<std::vector<LayerTween>> layer_tweens;
    mutable int next_tween_id = 1;
    /* M3.3f SceneScript shared object + persistent localStorage (per scene handle). */
    std::shared_ptr<std::map<std::string, ScriptValue>> shared_vars =
        std::make_shared<std::map<std::string, ScriptValue>>();
    /* M3.3k scene-global scripts (top-level scene.json "scripts"), run each build before layers. */
    std::vector<PropScript> scene_scripts;
    std::map<std::string, ScriptValue> ls_screen, ls_global;
    std::string ls_path;
    bool ls_loaded = false;
    std::mutex audio_mutex;
    std::vector<float> audio_pending; /* mono samples awaiting a 1024-sample window */
    double audio_cur[4] = {0.0, 0.0, 0.0, 0.0}; /* smoothed band values under audio_mutex */
    FbAudioCapture *audio_cap = nullptr;
};

namespace {

/* ---------------- M3.2h minimal SceneScript (JS subset) runtime ----------------
 * Clean-room tiny interpreter for the common `export function update(value) { ... }` form:
 * numbers / strings / booleans / arrays, arithmetic, comparisons, logic, ternary,
 * assignments and ++/--, let/const/var, if/else, while, for, return/break/continue,
 * Math.* and engine.runtime/frametime. Unsupported JS fails the script at open (diag) or
 * at run time (property keeps its timeline/base value); there is no step-loop risk. */

struct JsTok {
    enum Kind { Num, Str, Id, Sym, End } kind = End;
    double num = 0.0;
    std::string s;
};

/* M3.3d: a closure created by an arrow / function expression, with a snapshot of locals. */
struct JsClosure {
    std::vector<JsTok> body;
    std::vector<std::string> params;
    bool expr_body = false;
    std::map<std::string, ScriptValue> captured;
};

struct ScriptFn {
    std::vector<JsTok> body; /* tokens inside { ... } followed by End */
    std::vector<std::string> params;
};
struct ScriptProgram {
    std::vector<JsTok> body; /* update() body (legacy field used by fb_script_eval) */
    int nparams = 1;
    std::vector<JsTok> top; /* M3.3c: top-level module statements outside functions */
    ScriptFn init;          /* export function init() */
    ScriptFn apply_user;    /* export function applyUserProperties(props) */
    std::string apply_param;
    /* M3.3d cursor event handlers. */
    ScriptFn cursor_down;   /* export function cursorDown(event) */
    ScriptFn cursor_up;     /* export function cursorUp(event) */
    ScriptFn cursor_click;  /* export function cursorClick(event) */
    /* M3.3e hover / drag cursor events. */
    ScriptFn cursor_enter;  /* export function cursorEnter(event) */
    ScriptFn cursor_leave;  /* export function cursorLeave(event) */
    ScriptFn cursor_move;   /* export function cursorMove(event) */
    /* M3.3g ES module imports: alias -> module name (WEMath / WEColor / WEVector or a project module path). */
    std::vector<std::pair<std::string, std::string>> imports;
    /* M3.3k named top-level functions (event handlers + helper functions) and exported names. */
    std::map<std::string, ScriptFn> funcs;
    std::vector<std::string> exports;
    /* M3.3k project JS modules imported by this script: alias -> compiled module program. */
    std::map<std::string, std::shared_ptr<ScriptProgram>> user_modules;
};

static bool fb_js_tokenize(const std::string &src, std::vector<JsTok> &out, std::string &err) {
    size_t i = 0, n = src.size();
    auto is_id0 = [](unsigned char c) { return std::isalpha(c) || c == '_' || c == '$'; };
    auto is_idc = [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '$'; };
    while (i < n) {
        unsigned char c = (unsigned char)src[i];
        if (std::isspace(c)) {
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            size_t e = src.find("*/", i + 2);
            if (e == std::string::npos) {
                err = "unterminated comment";
                return false;
            }
            i = e + 2;
            continue;
        }
        if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)src[i + 1]))) {
            const char *start = src.c_str() + i;
            char *end = nullptr;
            double v = std::strtod(start, &end);
            if (end == start) {
                err = "bad number";
                return false;
            }
            JsTok t;
            t.kind = JsTok::Num;
            t.num = v;
            out.push_back(t);
            i = (size_t)(end - src.c_str());
            continue;
        }
        if (c == '"' || c == '\'') {
            char q = (char)c;
            i++;
            std::string s;
            bool closed = false;
            while (i < n) {
                char ch = src[i++];
                if (ch == q) {
                    closed = true;
                    break;
                }
                if (ch == '\\' && i < n) {
                    char e = src[i++];
                    switch (e) {
                    case 'n': s.push_back('\n'); break;
                    case 'r': s.push_back('\r'); break;
                    case 't': s.push_back('\t'); break;
                    case '0': s.push_back('\0'); break;
                    default: s.push_back(e); break;
                    }
                } else {
                    s.push_back(ch);
                }
            }
            if (!closed) {
                err = "unterminated string";
                return false;
            }
            JsTok t;
            t.kind = JsTok::Str;
            t.s = std::move(s);
            out.push_back(t);
            continue;
        }
        if (is_id0(c)) {
            size_t st = i++;
            while (i < n && is_idc((unsigned char)src[i])) i++;
            JsTok t;
            t.kind = JsTok::Id;
            t.s = src.substr(st, i - st);
            out.push_back(t);
            continue;
        }
        static const char *three[] = {"===", "!==", nullptr};
        static const char *two[] = {"==", "!=", "<=", ">=", "&&", "||", "++", "--", "+=", "-=", "*=", "/=", "%=", "=>", nullptr};
        bool matched = false;
        for (int k = 0; three[k]; k++) {
            if (src.compare(i, 3, three[k]) == 0) {
                JsTok t;
                t.kind = JsTok::Sym;
                t.s = three[k];
                out.push_back(t);
                i += 3;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        for (int k = 0; two[k]; k++) {
            if (src.compare(i, 2, two[k]) == 0) {
                JsTok t;
                t.kind = JsTok::Sym;
                t.s = two[k];
                out.push_back(t);
                i += 2;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        static const std::string singles = "+-*/%(){}[],.;?:<>!=";
        if (singles.find((char)c) != std::string::npos) {
            JsTok t;
            t.kind = JsTok::Sym;
            t.s = std::string(1, (char)c);
            out.push_back(t);
            i++;
            continue;
        }
        err = "unexpected character in script";
        return false;
    }
    JsTok e;
    e.kind = JsTok::End;
    out.push_back(e);
    return true;
}

/* M3.3c: scans a script into top-level module statements and named event functions
 * (update, init, applyUserProperties). Other functions are parsed over but not callable. */
static bool fb_js_extract_update(const std::vector<JsTok> &all, ScriptProgram &out, std::string &err,
                                 bool require_handler = true) {
    std::vector<JsTok> top;
    bool have_any = false;
    bool export_next = false; /* M3.3k: `export function f` marks the next function declaration exported */
    size_t i = 0;
    while (i < all.size() && all[i].kind != JsTok::End) {
        if (all[i].kind == JsTok::Id && all[i].s == "import") {
            /* M3.3g/k: import * as Alias from '<builtin | project module path>'; (default alias too). */
            size_t j = i + 1;
            std::string alias;
            if (j + 2 < all.size() && all[j].kind == JsTok::Sym && all[j].s == "*" && all[j + 1].kind == JsTok::Id &&
                all[j + 1].s == "as" && all[j + 2].kind == JsTok::Id) {
                alias = all[j + 2].s;
                j += 3;
            } else if (j < all.size() && all[j].kind == JsTok::Id) {
                alias = all[j].s;
                j += 1;
            } else {
                err = "malformed import";
                return false;
            }
            if (j + 1 >= all.size() || all[j].kind != JsTok::Id || all[j].s != "from" ||
                all[j + 1].kind != JsTok::Str) {
                err = "malformed import";
                return false;
            }
            const std::string mod = all[j + 1].s;
            if (mod.empty()) {
                err = "empty import module";
                return false;
            }
            out.imports.push_back({alias, mod});
            j += 2;
            if (j < all.size() && all[j].kind == JsTok::Sym && all[j].s == ";") j++;
            i = j;
            continue;
        }
        if (all[i].kind == JsTok::Id && all[i].s == "export" && i + 1 < all.size() &&
            all[i + 1].kind == JsTok::Id &&
            (all[i + 1].s == "function" || all[i + 1].s == "let" || all[i + 1].s == "const" ||
             all[i + 1].s == "var")) {
            export_next = true;
            i++;
            continue;
        }
        if (all[i].kind == JsTok::Id && all[i].s == "function") {
            if (i + 1 >= all.size() || all[i + 1].kind != JsTok::Id) {
                err = "malformed function";
                return false;
            }
            const std::string fname = all[i + 1].s;
            size_t j = i + 2;
            if (j >= all.size() || all[j].kind != JsTok::Sym || all[j].s != "(") {
                err = "malformed " + fname + " parameters";
                return false;
            }
            j++;
            ScriptFn fn;
            while (j < all.size() && all[j].kind != JsTok::End &&
                   !(all[j].kind == JsTok::Sym && all[j].s == ")")) {
                if (all[j].kind == JsTok::Id) fn.params.push_back(all[j].s);
                j++;
            }
            if (j >= all.size() || all[j].kind == JsTok::End) {
                err = "unterminated " + fname + " parameters";
                return false;
            }
            j++; /* ) */
            if (j >= all.size() || all[j].kind != JsTok::Sym || all[j].s != "{") {
                err = fname + " has no body";
                return false;
            }
            int depth = 0;
            size_t start = j + 1;
            bool closed = false;
            for (size_t k = j; k < all.size(); k++) {
                if (all[k].kind != JsTok::Sym) continue;
                if (all[k].s == "{") depth++;
                else if (all[k].s == "}") {
                    depth--;
                    if (depth == 0) {
                        fn.body.assign(all.begin() + (ptrdiff_t)start, all.begin() + (ptrdiff_t)k);
                        JsTok e;
                        e.kind = JsTok::End;
                        fn.body.push_back(e);
                        i = k + 1;
                        closed = true;
                        break;
                    }
                }
            }
            if (!closed) {
                err = "unterminated " + fname + " body";
                return false;
            }
            out.funcs[fname] = fn; /* M3.3k: named helper/event function, callable from scripts */
            if (export_next) out.exports.push_back(fname);
            export_next = false;
            if (fname == "update") {
                out.body = fn.body;
                out.nparams = std::max(1, (int)fn.params.size());
                have_any = true;
            } else if (fname == "init") {
                out.init = std::move(fn);
                have_any = true;
            } else if (fname == "applyUserProperties") {
                out.apply_param = fn.params.empty() ? "changedUserProperties" : fn.params[0];
                out.apply_user = std::move(fn);
                have_any = true;
            } else if (fname == "cursorDown") {
                out.cursor_down = std::move(fn);
                have_any = true;
            } else if (fname == "cursorUp") {
                out.cursor_up = std::move(fn);
                have_any = true;
            } else if (fname == "cursorClick") {
                out.cursor_click = std::move(fn);
                have_any = true;
            } else if (fname == "cursorEnter") {
                out.cursor_enter = std::move(fn);
                have_any = true;
            } else if (fname == "cursorLeave") {
                out.cursor_leave = std::move(fn);
                have_any = true;
            } else if (fname == "cursorMove") {
                out.cursor_move = std::move(fn);
                have_any = true;
            }
            continue;
        }
        top.push_back(all[i]);
        export_next = false; /* only the immediate declaration after `export` is exported */
        i++;
    }
    JsTok e;
    e.kind = JsTok::End;
    top.push_back(e);
    out.top = std::move(top);
    if (!have_any && require_handler) {
        err = "no update() function";
        return false;
    }
    return true;
}

static ScriptValue fb_js_from_json(const Json *v) {
    const Json *d = fb_dyn_value(v);
    if (!d) return ScriptValue();
    if (d->type == Json::Bool) return ScriptValue::boolean(d->b);
    if (d->type == Json::Num) return ScriptValue::number(d->n);
    if (d->type == Json::Str) {
        double num = 0.0;
        if (fb_json_num(d, num)) return ScriptValue::number(num);
        return ScriptValue::string(d->s);
    }
    if (d->type == Json::Arr) {
        std::vector<ScriptValue> a;
        for (const Json &e : d->a) a.push_back(fb_js_from_json(&e));
        return ScriptValue::array(std::move(a));
    }
    return ScriptValue();
}

/* ---- M3.3f SceneScript shared + localStorage backing store ----
 * localStorage: two JSON-value maps per scene handle ("screen" default, "global") persisted to
 * a per-project JSON file (<storage dir>/<fnv1a(project dir)>.json, each location <= 100,000
 * bytes of JSON text). shared: a process-wide-per-scene object started empty on every open. */
static const size_t kSceneStorageLimit = 100000;
static std::string g_fb_scene_storage_dir; /* test/tool override for the storage directory */
static ScriptValue fb_json_to_script(const Json *v, int depth = 0);

static void fb_json_escape_str(const std::string &s, std::string &out) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                snprintf(b, sizeof(b), "\\u%04x", (unsigned)c);
                out += b;
            } else {
                out += (char)c;
            }
            break;
        }
    }
    out += '"';
}

static bool fb_js_to_json_text(const ScriptValue &v, std::string &out, std::string &err) {
    switch (v.type) {
    case ScriptValue::Num:
        if (!std::isfinite(v.num)) {
            err = "non-finite number";
            return false;
        }
        {
            char b[48];
            snprintf(b, sizeof(b), "%.17g", v.num);
            out += b;
        }
        return true;
    case ScriptValue::Bool: out += v.b ? "true" : "false"; return true;
    case ScriptValue::Str: fb_json_escape_str(v.s, out); return true;
    case ScriptValue::Undef: out += "null"; return true;
    case ScriptValue::Arr: {
        out += '[';
        for (size_t i = 0; i < v.arr.size(); i++) {
            if (i) out += ',';
            if (!fb_js_to_json_text(v.arr[i], out, err)) return false;
        }
        out += ']';
        return true;
    }
    case ScriptValue::Obj: {
        if (!v.obj) {
            out += "null";
            return true;
        }
        out += '{';
        bool first = true;
        for (const auto &kv : *v.obj) {
            if (!first) out += ',';
            first = false;
            fb_json_escape_str(kv.first, out);
            out += ':';
            if (!fb_js_to_json_text(kv.second, out, err)) return false;
        }
        out += '}';
        return true;
    }
    default:
        err = "value is not JSON-serializable";
        return false;
    }
}

static bool fb_storage_map_json(const std::map<std::string, ScriptValue> &m, std::string &out, std::string &err) {
    out += '{';
    bool first = true;
    for (const auto &kv : m) {
        if (!first) out += ',';
        first = false;
        fb_json_escape_str(kv.first, out);
        out += ':';
        if (!fb_js_to_json_text(kv.second, out, err)) return false;
    }
    out += '}';
    return true;
}

static std::string fb_scene_storage_dir_path() {
    if (!g_fb_scene_storage_dir.empty()) return g_fb_scene_storage_dir;
    const char *la = std::getenv("LOCALAPPDATA");
    std::string base = (la && *la) ? std::string(la) : std::string(".");
    return base + "/frame-blood/scene-storage";
}

static std::string fb_scene_storage_path(const std::string &project_dir) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : project_dir) {
        h ^= (uint64_t)c;
        h *= 1099511628211ull;
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "%016llx.json", (unsigned long long)h);
    return fb_scene_storage_dir_path() + "/" + buf;
}

static void fb_storage_ensure(FbScene &sc) {
    if (sc.ls_loaded) return;
    sc.ls_loaded = true;
    if (sc.ls_path.empty()) return;
    std::ifstream f(sc.ls_path, std::ios::binary);
    if (!f) return;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.empty()) return;
    Json root;
    std::string jerr;
    if (!fb_parse_json((const uint8_t *)text.data(), text.size(), root, jerr) || root.type != Json::Obj) return;
    auto load_map = [](const Json *o, std::map<std::string, ScriptValue> &dst) {
        if (!o || o->type != Json::Obj) return;
        for (const auto &kv : o->o) dst[kv.first] = fb_json_to_script(&kv.second);
    };
    load_map(root.get("screen"), sc.ls_screen);
    load_map(root.get("global"), sc.ls_global);
}

static bool fb_storage_persist(FbScene &sc, std::string &err) {
    if (sc.ls_path.empty()) {
        err = "storage path unavailable";
        return false;
    }
    std::string sm, gm;
    if (!fb_storage_map_json(sc.ls_screen, sm, err) || !fb_storage_map_json(sc.ls_global, gm, err)) return false;
    std::error_code ec;
    std::filesystem::path p(sc.ls_path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(sc.ls_path, std::ios::binary | std::ios::trunc);
    if (!f) {
        err = "cannot write storage file";
        return false;
    }
    std::string out = "{\"screen\":" + sm + ",\"global\":" + gm + "}\n";
    f.write(out.data(), (std::streamsize)out.size());
    if (!f.good()) {
        err = "storage write failed";
        return false;
    }
    return true;
}

static ScriptValue fb_storage_get(FbScene &sc, int loc, const std::string &key) {
    fb_storage_ensure(sc);
    const auto &m = loc == 1 ? sc.ls_global : sc.ls_screen;
    auto it = m.find(key);
    return it == m.end() ? ScriptValue() : it->second;
}

static bool fb_storage_set(FbScene &sc, int loc, const std::string &key, const ScriptValue &val, std::string &err) {
    fb_storage_ensure(sc);
    auto &m = loc == 1 ? sc.ls_global : sc.ls_screen;
    std::map<std::string, ScriptValue> next = m;
    next[key] = val;
    std::string ser;
    if (!fb_storage_map_json(next, ser, err)) return false;
    if (ser.size() > kSceneStorageLimit) {
        err = "localStorage limit exceeded";
        return false;
    }
    std::map<std::string, ScriptValue> old = m;
    m = std::move(next);
    if (!fb_storage_persist(sc, err)) {
        m = std::move(old);
        return false;
    }
    return true;
}

static bool fb_storage_delete(FbScene &sc, int loc, const std::string &key) {
    fb_storage_ensure(sc);
    auto &m = loc == 1 ? sc.ls_global : sc.ls_screen;
    if (m.erase(key) == 0) return false;
    std::string err;
    (void)fb_storage_persist(sc, err);
    return true;
}

static bool fb_storage_clear(FbScene &sc, int loc) {
    fb_storage_ensure(sc);
    auto &m = loc == 1 ? sc.ls_global : sc.ls_screen;
    m.clear();
    std::string err;
    (void)fb_storage_persist(sc, err);
    return true;
}

/* M3.3j: strict JSON -> ScriptValue conversion (preserves strings verbatim; supports objects). */
static ScriptValue fb_json_to_script(const Json *v, int depth) {
    if (!v || depth > 64) return ScriptValue();
    switch (v->type) {
    case Json::Null: return ScriptValue();
    case Json::Bool: return ScriptValue::boolean(v->b);
    case Json::Num: return ScriptValue::number(v->n);
    case Json::Str: return ScriptValue::string(v->s);
    case Json::Arr: {
        std::vector<ScriptValue> a;
        for (const Json &e : v->a) a.push_back(fb_json_to_script(&e, depth + 1));
        return ScriptValue::array(std::move(a));
    }
    case Json::Obj: {
        auto m = std::make_shared<std::map<std::string, ScriptValue>>();
        for (const auto &kv : v->o) (*m)[kv.first] = fb_json_to_script(&kv.second, depth + 1);
        return ScriptValue::object(std::move(m));
    }
    }
    return ScriptValue();
}

static const Json *fb_prop_script_src(const Json *prop) {
    if (!prop || prop->type != Json::Obj) return nullptr;
    const Json *s = prop->get("script");
    return (s && s->type == Json::Str) ? s : nullptr;
}

/* M3.3k: compiles a JS module source into a ScriptProgram (module files need no event handler). */
static bool fb_js_compile_module(const std::string &src, std::shared_ptr<ScriptProgram> &out, std::string &err) {
    std::vector<JsTok> toks;
    if (!fb_js_tokenize(src, toks, err)) return false;
    auto prog = std::make_shared<ScriptProgram>();
    if (!fb_js_extract_update(toks, *prog, err, false)) return false;
    out = prog;
    return true;
}

/* M3.3k: resolves project-relative user module imports of `prog` into prog.user_modules
 * (recursively; builtins WEMath/WEColor/WEVector stay runtime builtins). */
static void fb_js_resolve_imports(ScriptProgram &prog, const Vfs *vfs, const std::string &label, Diag &diag,
                                  int depth) {
    for (const auto &im : prog.imports) {
        const std::string &alias = im.first;
        const std::string &mod = im.second;
        if (mod == "WEMath" || mod == "WEColor" || mod == "WEVector") continue;
        if (prog.user_modules.count(alias)) continue;
        if (!vfs) {
            diag.add("%s: module import '%s' ignored (no project files)", label.c_str(), mod.c_str());
            continue;
        }
        if (depth > 8) {
            diag.add("%s: module import '%s' ignored (nesting too deep)", label.c_str(), mod.c_str());
            continue;
        }
        std::string rel = mod;
        if (rel.rfind("./", 0) == 0) rel = rel.substr(2);
        std::vector<std::string> cands;
        auto addc = [&](const std::string &s) {
            if (!s.empty() && std::find(cands.begin(), cands.end(), s) == cands.end()) cands.push_back(s);
        };
        addc(rel);
        addc("scripts/" + rel);
        if (rel.size() < 3 || rel.compare(rel.size() - 3, 3, ".js") != 0) {
            addc(rel + ".js");
            addc("scripts/" + rel + ".js");
        }
        std::string src, got;
        for (const auto &c : cands) {
            std::vector<uint8_t> bytes;
            std::string rerr;
            if (fb_vfs_read(*vfs, c, bytes, rerr)) {
                src.assign(bytes.begin(), bytes.end());
                got = c;
                break;
            }
        }
        if (got.empty()) {
            diag.add("%s: module '%s' not found", label.c_str(), mod.c_str());
            continue;
        }
        std::shared_ptr<ScriptProgram> mp;
        std::string merr;
        if (!fb_js_compile_module(src, mp, merr)) {
            diag.add("%s: module '%s' ignored (%s)", label.c_str(), got.c_str(), merr.c_str());
            continue;
        }
        fb_js_resolve_imports(*mp, vfs, label, diag, depth + 1);
        prog.user_modules[alias] = mp;
    }
}

static bool fb_compile_script_src(const std::string &src, const std::string &label, const char *propname, PropScript &out,
                                  Diag &diag, const Vfs *vfs, bool require_handler) {
    out.prog.reset();
    out.rt.reset();
    out.props.clear();
    std::vector<JsTok> toks;
    std::string err;
    if (!fb_js_tokenize(src, toks, err)) {
        diag.add("%s: %s script ignored (%s)", label.c_str(), propname, err.c_str());
        return false;
    }
    auto prog = std::make_shared<ScriptProgram>();
    if (!fb_js_extract_update(toks, *prog, err, require_handler)) {
        diag.add("%s: %s script ignored (%s)", label.c_str(), propname, err.c_str());
        return false;
    }
    fb_js_resolve_imports(*prog, vfs, label, diag, 0);
    out.prog = prog;
    out.rt = std::make_shared<ScriptRuntime>();
    return true;
}

static bool fb_compile_script(const Json *prop, const std::string &label, const char *propname, PropScript &out,
                              Diag &diag, const Vfs *vfs = nullptr) {
    const Json *src = fb_prop_script_src(prop);
    if (!src) {
        out.prog.reset();
        out.rt.reset();
        out.props.clear();
        return false;
    }
    if (!fb_compile_script_src(src->s, label, propname, out, diag, vfs, true)) return false;
    if (const Json *sp = prop->get("scriptproperties"); sp && sp->type == Json::Obj) {
        for (const auto &kv : sp->o) {
            ScriptValue v;
            std::string user_key;
            const Json *val = nullptr;
            if (kv.second.type == Json::Obj) {
                val = kv.second.get("value");
                const Json *u = kv.second.get("user");
                if (u && u->type == Json::Str) user_key = u->s;
            } else {
                val = &kv.second;
            }
            if (val) v = fb_js_from_json(val);
            out.props.push_back({kv.first, v, user_key});
        }
    }
    return true;
}

/* Reads project.json `general.properties` defaults (loose file next to scene.pkg) into the
 * user-property map exposed to SceneScript as engine.userProperties / userProperties. */
static ScriptValue fb_js_user_value(const Json *v) {
    const Json *d = fb_dyn_value(v);
    if (!d) return ScriptValue();
    if (d->type == Json::Bool) return ScriptValue::boolean(d->b);
    if (d->type == Json::Num) return ScriptValue::number(d->n);
    if (d->type == Json::Arr) return fb_js_from_json(d);
    if (d->type == Json::Str) {
        double vals[4] = {0, 0, 0, 0};
        const char *p = d->s.c_str();
        int got = 0;
        bool all = true;
        while (*p && got < 4) {
            while (*p == ' ' || *p == '\t' || *p == ',') ++p;
            if (!*p) break;
            char *e = nullptr;
            double x = std::strtod(p, &e);
            if (e == p || !std::isfinite(x)) {
                all = false;
                break;
            }
            vals[got++] = x;
            p = e;
        }
        if (all && got > 0) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
            if (!*p) {
                if (got == 1) return ScriptValue::number(vals[0]);
                std::vector<ScriptValue> arr;
                for (int i = 0; i < got; i++) arr.push_back(ScriptValue::number(vals[i]));
                return ScriptValue::array(std::move(arr));
            }
        }
        return ScriptValue::string(d->s);
    }
    return ScriptValue();
}

static void fb_load_user_props(const std::string &dir, std::map<std::string, ScriptValue> &out) {
    out.clear();
    std::vector<uint8_t> bytes;
    std::string err;
    if (!fb_read_file(fb_join_path(dir, "project.json"), bytes, 4ull * 1024 * 1024, err)) return;
    Json root;
    std::string jerr;
    if (!fb_parse_json(bytes.data(), bytes.size(), root, jerr) || root.type != Json::Obj) return;
    const Json *general = root.get("general");
    if (!general || general->type != Json::Obj) return;
    const Json *props = general->get("properties");
    if (!props || props->type != Json::Obj) return;
    for (const auto &kv : props->o) {
        const Json *entry = &kv.second;
        const Json *val = entry;
        if (entry->type == Json::Obj) val = entry->get("value");
        if (val) out[kv.first] = fb_js_user_value(val);
    }
}

static bool fb_js_invoke(const JsClosure &cl, const std::vector<ScriptValue> &args, const ScriptCtx *ctx, double now,
                         ScriptRuntime *rt, std::map<std::string, ScriptValue> *globals, ScriptValue &ret,
                         std::string &err);

struct JsInterp {
    const std::vector<JsTok> *toks = nullptr;
    size_t pos = 0;
    std::map<std::string, ScriptValue> vars;
    std::map<std::string, ScriptValue> *globals = nullptr; /* M3.3c persistent module variables */
    bool module_scope = false;                             /* top-level run: declarations go to globals */
    ScriptRuntime *rt = nullptr;                           /* M3.3d timer storage for this script */
    const ScriptCtx *ctx = nullptr;
    double now = 0.0;
    int steps = 0;
    bool failed = false;
    std::string err;

    const JsTok &cur() const { return (*toks)[std::min(pos, toks->size() - 1)]; }
    const JsTok &peek(size_t k = 1) const { return (*toks)[std::min(pos + k, toks->size() - 1)]; }
    bool is_sym(const char *s) const { return cur().kind == JsTok::Sym && cur().s == s; }
    bool is_id(const char *s) const { return cur().kind == JsTok::Id && cur().s == s; }
    bool eat_sym(const char *s) {
        if (is_sym(s)) {
            pos++;
            return true;
        }
        return false;
    }
    bool expect_sym(const char *s) {
        if (!eat_sym(s)) {
            fail(std::string("expected '") + s + "'");
            return false;
        }
        return true;
    }
    void fail(const std::string &m) {
        if (!failed) {
            failed = true;
            err = m;
        }
    }
    void tick() {
        if (++steps > 100000) fail("step limit");
    }

    double to_num(const ScriptValue &v) const {
        switch (v.type) {
        case ScriptValue::Num: return v.num;
        case ScriptValue::Bool: return v.b ? 1.0 : 0.0;
        case ScriptValue::Str: {
            char *e = nullptr;
            double n = std::strtod(v.s.c_str(), &e);
            if (e == v.s.c_str() || !std::isfinite(n)) return std::isnan(n) ? n : 0.0;
            while (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') ++e;
            return *e ? std::nan("") : n;
        }
        case ScriptValue::Arr: return v.arr.empty() ? 0.0 : to_num(v.arr[0]);
        default: return 0.0;
        }
    }
    bool truthy(const ScriptValue &v) const {
        switch (v.type) {
        case ScriptValue::Num: return v.num != 0.0 && !std::isnan(v.num);
        case ScriptValue::Bool: return v.b;
        case ScriptValue::Str: return !v.s.empty();
        case ScriptValue::Arr: return !v.arr.empty();
        case ScriptValue::Obj: return v.obj != nullptr;
        case ScriptValue::Func: return v.fn != nullptr;
        default: return false;
        }
    }
    std::string to_str(const ScriptValue &v) const {
        switch (v.type) {
        case ScriptValue::Str: return v.s;
        case ScriptValue::Bool: return v.b ? "true" : "false";
        case ScriptValue::Num: {
            char b[64];
            if (std::isfinite(v.num) && std::fabs(v.num - std::round(v.num)) < 1e-12 && std::fabs(v.num) < 1e15)
                snprintf(b, sizeof(b), "%.0f", v.num);
            else
                snprintf(b, sizeof(b), "%.15g", v.num);
            return b;
        }
        case ScriptValue::Arr: {
            std::string s;
            for (size_t i = 0; i < v.arr.size(); i++) {
                if (i) s += ",";
                s += to_str(v.arr[i]);
            }
            return s;
        }
        case ScriptValue::Obj: return "[object Object]";
        case ScriptValue::Func: return "function";
        default: return "undefined";
        }
    }
    ScriptValue get_var(const std::string &name) const {
        auto it = vars.find(name);
        if (it != vars.end()) return it->second;
        if (globals) {
            auto g = globals->find(name);
            if (g != globals->end()) return g->second;
        }
        return ScriptValue();
    }
    /* M3.3c: mutable binding lookup (local -> persistent module global -> new local). */
    ScriptValue *slot(const std::string &name) {
        if (module_scope && globals) return &(*globals)[name];
        auto it = vars.find(name);
        if (it != vars.end()) return &it->second;
        if (globals) {
            auto g = globals->find(name);
            if (g != globals->end()) return &g->second;
        }
        return &vars[name];
    }
    ScriptValue binary(const std::string &op, const ScriptValue &a, const ScriptValue &b) {
        if (op == "+") {
            if (a.type == ScriptValue::Str || b.type == ScriptValue::Str)
                return ScriptValue::string(to_str(a) + to_str(b));
            if (a.type == ScriptValue::Arr || b.type == ScriptValue::Arr) {
                double x = to_num(a), y = to_num(b);
                return ScriptValue::number(x + y);
            }
            return ScriptValue::number(to_num(a) + to_num(b));
        }
        if (op == "==" || op == "!=" || op == "===" || op == "!==") {
            bool strict = op.size() == 3;
            bool eq = false;
            if (strict) {
                if (a.type == b.type) {
                    switch (a.type) {
                    case ScriptValue::Num: eq = (a.num == b.num); break;
                    case ScriptValue::Bool: eq = (a.b == b.b); break;
                    case ScriptValue::Str: eq = (a.s == b.s); break;
                    case ScriptValue::Arr: eq = (&a == &b); break;
                    default: eq = true; break;
                    }
                }
            } else if (a.type == ScriptValue::Str && b.type == ScriptValue::Str) {
                eq = a.s == b.s;
            } else if (a.type == ScriptValue::Bool && b.type == ScriptValue::Bool) {
                eq = a.b == b.b;
            } else if (a.type == ScriptValue::Undef && b.type == ScriptValue::Undef) {
                eq = true;
            } else {
                double x = to_num(a), y = to_num(b);
                eq = (x == y);
            }
            bool neg = (op == "!=" || op == "!==");
            return ScriptValue::boolean(neg ? !eq : eq);
        }
        if (op == "<" || op == "<=" || op == ">" || op == ">=") {
            bool both_str = a.type == ScriptValue::Str && b.type == ScriptValue::Str;
            int cmp = 0;
            if (both_str) cmp = a.s.compare(b.s);
            else {
                double x = to_num(a), y = to_num(b);
                if (std::isnan(x) || std::isnan(y)) return ScriptValue::boolean(false);
                cmp = x < y ? -1 : (x > y ? 1 : 0);
            }
            bool r = op == "<" ? cmp < 0 : op == "<=" ? cmp <= 0 : op == ">" ? cmp > 0 : cmp >= 0;
            return ScriptValue::boolean(r);
        }
        double x = to_num(a), y = to_num(b);
        if (op == "-") return ScriptValue::number(x - y);
        if (op == "*") return ScriptValue::number(x * y);
        if (op == "/") return ScriptValue::number(x / y);
        if (op == "%") return ScriptValue::number(std::fmod(x, y));
        return ScriptValue::number(std::nan(""));
    }

    std::vector<ScriptValue> parse_args() {
        std::vector<ScriptValue> args;
        if (!expect_sym("(")) return args;
        if (eat_sym(")")) return args;
        while (!failed) {
            args.push_back(expr());
            if (eat_sym(",")) continue;
            expect_sym(")");
            break;
        }
        return args;
    }

    ScriptValue call_closure(const ScriptValue &fnv, const std::vector<ScriptValue> &args);

    /* M3.3h: Vec2 / Vec3 / Vec4 object creation (shared map {x,y,z,w}). */
    ScriptValue vec_object(int n, const std::vector<ScriptValue> &args) {
        static const char *keys[4] = {"x", "y", "z", "w"};
        auto m = std::make_shared<std::map<std::string, ScriptValue>>();
        for (int i = 0; i < n && i < 4; i++)
            (*m)[keys[i]] = ScriptValue::number(i < (int)args.size() ? to_num(args[i]) : 0.0);
        return ScriptValue::object(std::move(m));
    }

    /* M3.3j: array and string methods (map/filter/forEach/push/pop/reverse/join/slice/
     * indexOf/split/trim/substring/substr/charAt/case/replace/startsWith/endsWith). */
    ScriptValue call_value_method(ScriptValue base, const std::string &prop, std::vector<ScriptValue> &args,
                                  const std::string &lval, bool &handled) {
        handled = true;
        auto writeback = [&]() {
            if (!lval.empty() && (vars.count(lval) || (globals && globals->count(lval)))) *slot(lval) = base;
        };
        auto norm_slice = [](double dv, int n, int def) {
            if (!std::isfinite(dv)) return def;
            int i = (int)dv;
            if (i < 0) i = std::max(0, n + i);
            return std::clamp(i, 0, n);
        };
        if (base.type == ScriptValue::Arr) {
            auto &a = base.arr;
            const int n = (int)a.size();
            if (prop == "push") {
                for (const ScriptValue &v : args) a.push_back(v);
                writeback();
                return ScriptValue::number((double)a.size());
            }
            if (prop == "pop") {
                if (a.empty()) return ScriptValue();
                ScriptValue v = a.back();
                a.pop_back();
                writeback();
                return v;
            }
            if (prop == "shift") {
                if (a.empty()) return ScriptValue();
                ScriptValue v = a.front();
                a.erase(a.begin());
                writeback();
                return v;
            }
            if (prop == "reverse") {
                std::reverse(a.begin(), a.end());
                writeback();
                return base;
            }
            if (prop == "indexOf") {
                if (args.empty()) return ScriptValue::number(-1.0);
                for (int i = 0; i < n; i++)
                    if (truthy(binary("===", a[(size_t)i], args[0]))) return ScriptValue::number((double)i);
                return ScriptValue::number(-1.0);
            }
            if (prop == "join") {
                const std::string sep = args.empty() ? "," : to_str(args[0]);
                std::string out;
                for (int i = 0; i < n; i++) {
                    if (i) out += sep;
                    out += to_str(a[(size_t)i]);
                }
                return ScriptValue::string(out);
            }
            if (prop == "slice") {
                const int i0 = args.size() > 0 ? norm_slice(to_num(args[0]), n, 0) : 0;
                const int i1 = args.size() > 1 ? norm_slice(to_num(args[1]), n, n) : n;
                std::vector<ScriptValue> out;
                for (int i = i0; i < i1; i++) out.push_back(a[(size_t)i]);
                return ScriptValue::array(std::move(out));
            }
            if (prop == "map" || prop == "filter" || prop == "forEach") {
                if (args.empty() || args[0].type != ScriptValue::Func) {
                    fail(prop + " needs a callback function");
                    return ScriptValue();
                }
                std::vector<ScriptValue> out;
                for (int i = 0; i < n && !failed; i++) {
                    std::vector<ScriptValue> cargs = {a[(size_t)i], ScriptValue::number((double)i)};
                    ScriptValue r = call_closure(args[0], cargs);
                    if (failed) return ScriptValue();
                    if (prop == "map") out.push_back(r);
                    else if (prop == "filter" && truthy(r)) out.push_back(a[(size_t)i]);
                }
                if (prop == "forEach") return ScriptValue();
                return ScriptValue::array(std::move(out));
            }
            handled = false;
            return base;
        }
        if (base.type == ScriptValue::Str) {
            const std::string &s = base.s;
            const int n = (int)s.size();
            if (prop == "toUpperCase" || prop == "toLowerCase") {
                std::string r = s;
                for (char &c : r)
                    c = (char)(prop == "toUpperCase" ? std::toupper((unsigned char)c) : std::tolower((unsigned char)c));
                return ScriptValue::string(r);
            }
            if (prop == "trim") {
                size_t a0 = 0, a1 = s.size();
                while (a0 < a1 && std::isspace((unsigned char)s[a0])) a0++;
                while (a1 > a0 && std::isspace((unsigned char)s[a1 - 1])) a1--;
                return ScriptValue::string(s.substr(a0, a1 - a0));
            }
            if (prop == "indexOf") {
                const std::string sub = args.empty() ? "" : to_str(args[0]);
                const size_t p = s.find(sub);
                return ScriptValue::number(p == std::string::npos ? -1.0 : (double)p);
            }
            if (prop == "startsWith") {
                const std::string sub = args.empty() ? "" : to_str(args[0]);
                return ScriptValue::boolean(s.rfind(sub, 0) == 0);
            }
            if (prop == "endsWith") {
                const std::string sub = args.empty() ? "" : to_str(args[0]);
                return ScriptValue::boolean(sub.size() <= s.size() &&
                                            s.compare(s.size() - sub.size(), sub.size(), sub) == 0);
            }
            if (prop == "replace") {
                if (args.size() < 2) return ScriptValue::string(s);
                const std::string from = to_str(args[0]), to = to_str(args[1]);
                const size_t p = s.find(from);
                if (p == std::string::npos) return ScriptValue::string(s);
                std::string r = s;
                r.replace(p, from.size(), to);
                return ScriptValue::string(r);
            }
            if (prop == "substring") {
                int i0 = args.size() > 0 ? (int)to_num(args[0]) : 0;
                int i1 = args.size() > 1 ? (int)to_num(args[1]) : n;
                i0 = std::clamp(i0, 0, n);
                i1 = std::clamp(i1, 0, n);
                if (i0 > i1) std::swap(i0, i1);
                return ScriptValue::string(s.substr((size_t)i0, (size_t)(i1 - i0)));
            }
            if (prop == "substr") {
                int st = args.size() > 0 ? (int)to_num(args[0]) : 0;
                int len = args.size() > 1 ? (int)to_num(args[1]) : n - st;
                if (st < 0) st = std::max(0, n + st);
                st = std::clamp(st, 0, n);
                len = std::clamp(len, 0, n - st);
                return ScriptValue::string(s.substr((size_t)st, (size_t)len));
            }
            if (prop == "slice") {
                const int i0 = args.size() > 0 ? norm_slice(to_num(args[0]), n, 0) : 0;
                const int i1 = args.size() > 1 ? norm_slice(to_num(args[1]), n, n) : n;
                if (i0 >= i1) return ScriptValue::string("");
                return ScriptValue::string(s.substr((size_t)i0, (size_t)(i1 - i0)));
            }
            if (prop == "charAt") {
                const int i = args.empty() ? 0 : (int)to_num(args[0]);
                if (i < 0 || i >= n) return ScriptValue::string("");
                return ScriptValue::string(s.substr((size_t)i, 1));
            }
            if (prop == "split") {
                std::vector<ScriptValue> out;
                if (args.empty()) {
                    out.push_back(ScriptValue::string(s));
                    return ScriptValue::array(std::move(out));
                }
                const std::string sep = to_str(args[0]);
                if (sep.empty()) {
                    for (char c : s) out.push_back(ScriptValue::string(std::string(1, c)));
                    return ScriptValue::array(std::move(out));
                }
                size_t st = 0;
                while (true) {
                    const size_t p = s.find(sep, st);
                    if (p == std::string::npos) {
                        out.push_back(ScriptValue::string(s.substr(st)));
                        break;
                    }
                    out.push_back(ScriptValue::string(s.substr(st, p - st)));
                    st = p + sep.size();
                }
                return ScriptValue::array(std::move(out));
            }
            handled = false;
            return base;
        }
        handled = false;
        return base;
    }

    ScriptValue call_builtin(const std::string &obj, const std::string &fn, std::vector<ScriptValue> &args) {
        if (obj.rfind("usermod:", 0) == 0) {
            /* M3.3k: call a function of an imported project module (module's own runtime/globals). */
            const std::string alias = obj.substr(8);
            if (!rt) {
                fail("module '" + alias + "' is unavailable");
                return ScriptValue();
            }
            auto mit = rt->modules.find(alias);
            if (mit == rt->modules.end() || !mit->second || !mit->second->rt) {
                fail("unknown module '" + alias + "'");
                return ScriptValue();
            }
            ScriptRuntime &mrt = *mit->second->rt;
            auto fit = mrt.globals.find(fn);
            if (fit == mrt.globals.end() || fit->second.type != ScriptValue::Func || !fit->second.fn) {
                fail("module '" + alias + "' has no function '" + fn + "'");
                return ScriptValue();
            }
            ScriptValue ret;
            std::string err;
            if (!fb_js_invoke(*fit->second.fn, args, ctx, now, &mrt, &mrt.globals, ret, err)) {
                if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "script error: %s\n", err.c_str());
                fail("module '" + alias + "' error: " + err);
                return ScriptValue();
            }
            return ret;
        }
        auto arg = [&](size_t i) { return i < args.size() ? to_num(args[i]) : std::nan(""); };
        auto vec_arg = [&](size_t idx, double *dst, int n) -> bool {
            if (idx >= args.size()) return false;
            const ScriptValue &v = args[idx];
            if (v.type == ScriptValue::Arr && !v.arr.empty()) {
                const auto &a = v.arr;
                for (int k = 0; k < n; k++) dst[k] = to_num(a[(size_t)std::min((size_t)k, a.size() - 1)]);
                return true;
            }
            if (v.type == ScriptValue::Obj && v.obj) {
                static const char *keys[4] = {"x", "y", "z", "w"};
                for (int k = 0; k < n && k < 4; k++) {
                    auto it = v.obj->find(keys[k]);
                    if (it == v.obj->end()) return false;
                    dst[k] = to_num(it->second);
                }
                return true;
            }
            return false;
        };
        if (obj == "Vec2" || obj == "Vec3" || obj == "Vec4")
            return vec_object(obj == "Vec2" ? 2 : obj == "Vec3" ? 3 : 4, args);
        auto vec_rgb = [](double x, double y, double z) {
            return ScriptValue::array({ScriptValue::number(x), ScriptValue::number(y), ScriptValue::number(z)});
        };
        if (obj == "JSON") {
            /* M3.3j: JSON.stringify(value) / JSON.parse(text) (objects supported). */
            if (fn == "stringify") {
                if (args.empty()) return ScriptValue();
                std::string out, jerr;
                if (!fb_js_to_json_text(args[0], out, jerr)) return ScriptValue();
                return ScriptValue::string(out);
            }
            if (fn == "parse") {
                if (args.empty() || args[0].type != ScriptValue::Str) {
                    fail("JSON.parse needs a string");
                    return ScriptValue();
                }
                const std::string &txt = args[0].s;
                Json root;
                std::string jerr;
                if (!fb_parse_json((const uint8_t *)txt.data(), txt.size(), root, jerr)) {
                    fail("JSON.parse error: " + jerr);
                    return ScriptValue();
                }
                return fb_json_to_script(&root);
            }
            fail("unsupported JSON." + fn);
            return ScriptValue();
        }
        if (obj == "localStorage") {
            /* M3.3f: localStorage.get/set/delete/clear with optional location ("screen"/"global"). */
            if (!ctx || !ctx->fb) {
                fail("localStorage unavailable");
                return ScriptValue();
            }
            FbScene &fb = *ctx->fb;
            auto loc_of = [&](size_t idx) -> int {
                return (args.size() > idx && args[idx].type == ScriptValue::Str && args[idx].s == "global") ? 1 : 0;
            };
            if (fn == "get") {
                if (args.empty()) {
                    fail("localStorage.get needs a key");
                    return ScriptValue();
                }
                return fb_storage_get(fb, loc_of(1), to_str(args[0]));
            }
            if (fn == "set") {
                if (args.size() < 2) {
                    fail("localStorage.set needs a key and value");
                    return ScriptValue();
                }
                std::string serr;
                if (!fb_storage_set(fb, loc_of(2), to_str(args[0]), args[1], serr)) {
                    fail("localStorage.set: " + serr);
                    return ScriptValue();
                }
                return ScriptValue();
            }
            if (fn == "delete") {
                if (args.empty()) {
                    fail("localStorage.delete needs a key");
                    return ScriptValue();
                }
                return ScriptValue::boolean(fb_storage_delete(fb, loc_of(1), to_str(args[0])));
            }
            if (fn == "clear") return ScriptValue::boolean(fb_storage_clear(fb, loc_of(0)));
            fail("unsupported localStorage." + fn);
            return ScriptValue();
        }
        if (obj == "changedProperties") {
            /* M3.3c: applyUserProperties(changedUserProperties) event argument object. */
            if (fn == "hasOwnProperty") {
                bool has = false;
                if (!args.empty() && ctx && ctx->user) has = ctx->user->find(to_str(args[0])) != ctx->user->end();
                return ScriptValue::boolean(has);
            }
            fail("unsupported changedUserProperties." + fn);
            return ScriptValue();
        }
        if (obj == "console") {
            /* M3.3c: console.log/warn/error are no-ops unless FB_SCRIPT_DEBUG is set. */
            if (fn == "log" || fn == "warn" || fn == "error") {
                if (std::getenv("FB_SCRIPT_DEBUG")) {
                    std::string msg;
                    for (size_t i = 0; i < args.size(); i++) {
                        if (i) msg += " ";
                        msg += to_str(args[i]);
                    }
                    std::fprintf(stderr, "console.%s: %s\n", fn.c_str(), msg.c_str());
                }
                return ScriptValue();
            }
            fail("unsupported console." + fn);
            return ScriptValue();
        }
        if (obj == "Math") {
            double a = arg(0);
            if (fn == "abs") return ScriptValue::number(std::fabs(a));
            if (fn == "floor") return ScriptValue::number(std::floor(a));
            if (fn == "ceil") return ScriptValue::number(std::ceil(a));
            if (fn == "round") return ScriptValue::number(std::floor(a + 0.5));
            if (fn == "trunc") return ScriptValue::number(std::trunc(a));
            if (fn == "sign") return ScriptValue::number(a > 0 ? 1.0 : (a < 0 ? -1.0 : 0.0));
            if (fn == "sqrt") return ScriptValue::number(std::sqrt(a));
            if (fn == "sin") return ScriptValue::number(std::sin(a));
            if (fn == "cos") return ScriptValue::number(std::cos(a));
            if (fn == "tan") return ScriptValue::number(std::tan(a));
            if (fn == "asin") return ScriptValue::number(std::asin(a));
            if (fn == "acos") return ScriptValue::number(std::acos(a));
            if (fn == "atan") return ScriptValue::number(std::atan(a));
            if (fn == "sinh") return ScriptValue::number(std::sinh(a));
            if (fn == "cosh") return ScriptValue::number(std::cosh(a));
            if (fn == "tanh") return ScriptValue::number(std::tanh(a));
            if (fn == "exp") return ScriptValue::number(std::exp(a));
            if (fn == "log") return ScriptValue::number(std::log(a));
            if (fn == "log2") return ScriptValue::number(std::log2(a));
            if (fn == "log10") return ScriptValue::number(std::log10(a));
            if (fn == "atan2") return ScriptValue::number(std::atan2(a, arg(1)));
            if (fn == "pow") return ScriptValue::number(std::pow(a, arg(1)));
            if (fn == "hypot") return ScriptValue::number(std::hypot(a, arg(1)));
            if (fn == "min" || fn == "max") {
                if (args.empty()) return ScriptValue::number(fn == "min" ? INFINITY : -INFINITY);
                double r = to_num(args[0]);
                for (size_t i = 1; i < args.size(); i++)
                    r = fn == "min" ? std::min(r, to_num(args[i])) : std::max(r, to_num(args[i]));
                return ScriptValue::number(r);
            }
            fail("unsupported Math." + fn);
            return ScriptValue();
        }
        if (obj == "WEMath" || obj == "module:WEMath") {
            /* M3.3g: WEMath module (deg/rad conversion constants live in get_builtin_prop). */
            const double a = arg(0), b = arg(1), c = arg(2);
            if (fn == "degToRad") return ScriptValue::number(a * 3.14159265358979323846 / 180.0);
            if (fn == "radToDeg") return ScriptValue::number(a * 180.0 / 3.14159265358979323846);
            if (fn == "smoothStep") {
                double t;
                if (std::fabs(b - a) < 1e-12) t = c >= b ? 1.0 : 0.0;
                else t = std::clamp((c - a) / (b - a), 0.0, 1.0);
                return ScriptValue::number(t * t * (3.0 - 2.0 * t));
            }
            if (fn == "mix") return ScriptValue::number(a + (b - a) * c);
            fail("unsupported WEMath." + fn);
            return ScriptValue();
        }
        if (obj == "WEColor" || obj == "module:WEColor") {
            /* M3.3g: WEColor module (rgb2hsv / hsv2rgb / normalizeColor / expandColor). */
            double v[3] = {0.0, 0.0, 0.0};
            if (fn == "rgb2hsv" || fn == "hsv2rgb" || fn == "normalizeColor" || fn == "expandColor") {
                if (!vec_arg(0, v, 3)) {
                    fail("WEColor." + fn + " needs a vec3");
                    return ScriptValue();
                }
            }
            if (fn == "rgb2hsv") {
                const double r = v[0], g = v[1], b = v[2];
                const double mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
                const double d = mx - mn;
                double h = 0.0;
                const double s = mx > 1e-12 ? d / mx : 0.0;
                if (d > 1e-12) {
                    if (mx == r) h = (g - b) / d;
                    else if (mx == g) h = (b - r) / d + 2.0;
                    else h = (r - g) / d + 4.0;
                    h /= 6.0;
                    if (h < 0.0) h += 1.0;
                }
                return vec_rgb(h, s, mx);
            }
            if (fn == "hsv2rgb") {
                double h = v[0], s = v[1], val = v[2];
                h = h - std::floor(h);
                const double hh = h * 6.0;
                const int i = ((int)std::floor(hh)) % 6;
                const double f = hh - std::floor(hh);
                const double p = val * (1.0 - s), q = val * (1.0 - f * s), t = val * (1.0 - (1.0 - f) * s);
                switch (i) {
                case 0: return vec_rgb(val, t, p);
                case 1: return vec_rgb(q, val, p);
                case 2: return vec_rgb(p, val, t);
                case 3: return vec_rgb(p, q, val);
                case 4: return vec_rgb(t, p, val);
                default: return vec_rgb(val, p, q);
                }
            }
            if (fn == "normalizeColor") return vec_rgb(v[0] / 255.0, v[1] / 255.0, v[2] / 255.0);
            if (fn == "expandColor") return vec_rgb(v[0] * 255.0, v[1] * 255.0, v[2] * 255.0);
            fail("unsupported WEColor." + fn);
            return ScriptValue();
        }
        if (obj == "WEVector" || obj == "module:WEVector") {
            /* M3.3g: WEVector module (angleVector2 / vectorAngle2, degrees). */
            if (fn == "angleVector2") {
                const double r = arg(0) * 3.14159265358979323846 / 180.0;
                return ScriptValue::array({ScriptValue::number(std::cos(r)), ScriptValue::number(std::sin(r))});
            }
            if (fn == "vectorAngle2") {
                double v2[2] = {0.0, 0.0};
                if (!vec_arg(0, v2, 2)) {
                    fail("WEVector.vectorAngle2 needs a vec2");
                    return ScriptValue();
                }
                if (std::fabs(v2[0]) < 1e-12 && std::fabs(v2[1]) < 1e-12) return ScriptValue::number(0.0);
                return ScriptValue::number(std::atan2(v2[1], v2[0]) * 180.0 / 3.14159265358979323846);
            }
            fail("unsupported WEVector." + fn);
            return ScriptValue();
        }
        if (obj == "engine") {
            if (fn == "getTime" || fn == "runtime") return ScriptValue::number(now);
            if (fn == "setTimeout" || fn == "setInterval") {
                /* M3.3d timers: schedule callback on the scene clock; returns a cancel handle. */
                if (!rt) {
                    fail(fn + " unavailable");
                    return ScriptValue();
                }
                if (args.empty() || args[0].type != ScriptValue::Func) {
                    fail(fn + " needs a callback function");
                    return ScriptValue();
                }
                double ms = args.size() > 1 ? to_num(args[1]) : 0.0;
                if (!std::isfinite(ms) || ms < 0.0) ms = 0.0;
                if (fn == "setInterval" && !(ms > 0.0)) return ScriptValue(); /* invalid interval -> null */
                ScriptTimer t;
                t.id = rt->next_timer_id++;
                t.delay = ms / 1000.0;
                t.due = now + t.delay;
                t.interval = fn == "setInterval";
                t.active = true;
                t.callback = args[0];
                rt->timers.push_back(std::move(t));
                return ScriptValue::builtin("timer:" + std::to_string(rt->next_timer_id - 1));
            }
            if (fn == "animate") {
                /* M3.3i: engine.animate(thisLayer, property, [from,] to, options). */
                if (!ctx || !ctx->fb || ctx->layer_index < 0) {
                    fail("engine.animate unavailable");
                    return ScriptValue();
                }
                FbScene &fb = *ctx->fb;
                if (args.empty() || args[0].type != ScriptValue::Builtin || args[0].s != "thisLayer") {
                    fail("engine.animate supports thisLayer only");
                    return ScriptValue();
                }
                if (args.size() < 3 || args[1].type != ScriptValue::Str) {
                    fail("engine.animate needs a property name and target");
                    return ScriptValue();
                }
                const std::string prop = args[1].s;
                const int comps = prop == "alpha" || prop == "brightness" ? 1
                                  : prop == "origin" || prop == "scale" ? 2
                                  : prop == "color" ? 3
                                  : -1;
                if (comps < 0) {
                    fail("unsupported animate property '" + prop + "'");
                    return ScriptValue();
                }
                ScriptValue from_v, to_v, opts;
                bool has_from = false;
                if (args.size() >= 5) {
                    from_v = args[2];
                    to_v = args[3];
                    opts = args[4];
                    has_from = true;
                } else {
                    to_v = args[2];
                    if (args.size() > 3) opts = args[3];
                }
                LayerTween tw;
                tw.id = fb.next_tween_id++;
                tw.prop = prop;
                tw.comps = comps;
                tw.start_time = now;
                tw.owner_rt = rt;
                if (opts.type == ScriptValue::Obj && opts.obj) {
                    const auto &om = *opts.obj;
                    auto hask = [&](const char *k) { return om.find(k) != om.end(); };
                    auto numk = [&](const char *k) {
                        auto it = om.find(k);
                        return it == om.end() ? 0.0 : to_num(it->second);
                    };
                    if (hask("seconds")) tw.duration = numk("seconds");
                    else if (hask("milliseconds")) tw.duration = numk("milliseconds") / 1000.0;
                    if (hask("delayseconds")) tw.delay = numk("delayseconds");
                    else if (hask("delaymilliseconds")) tw.delay = numk("delaymilliseconds") / 1000.0;
                    if (hask("easing")) tw.easing = (int)numk("easing");
                    auto oc = om.find("onComplete");
                    if (oc != om.end() && oc->second.type == ScriptValue::Func) tw.on_complete = oc->second;
                    auto onx = om.find("onCancelled");
                    if (onx != om.end() && onx->second.type == ScriptValue::Func) tw.on_cancel = onx->second;
                }
                if (!std::isfinite(tw.duration) || tw.duration < 0.0) tw.duration = 0.0;
                if (!std::isfinite(tw.delay) || tw.delay < 0.0) tw.delay = 0.0;
                tw.easing = std::clamp(tw.easing, 0, 3);
                auto read_comps = [&](const ScriptValue &v, double *outv) -> bool {
                    if (v.type == ScriptValue::Num) {
                        for (int k = 0; k < comps; k++) outv[k] = to_num(v);
                        return true;
                    }
                    if (v.type == ScriptValue::Arr && !v.arr.empty()) {
                        for (int k = 0; k < comps; k++)
                            outv[k] = to_num(v.arr[(size_t)std::min((size_t)k, v.arr.size() - 1)]);
                        return true;
                    }
                    if (v.type == ScriptValue::Obj && v.obj) {
                        static const char *keys[3] = {"x", "y", "z"};
                        for (int k = 0; k < comps && k < 3; k++) {
                            auto it = v.obj->find(keys[k]);
                            if (it == v.obj->end()) return false;
                            outv[k] = to_num(it->second);
                        }
                        return true;
                    }
                    return false;
                };
                if (!read_comps(to_v, tw.target)) {
                    fail("engine.animate target must be a number or vector");
                    return ScriptValue();
                }
                if (has_from) {
                    if (!read_comps(from_v, tw.start)) {
                        fail("engine.animate from must be a number or vector");
                        return ScriptValue();
                    }
                } else {
                    ScriptValue cur;
                    if (ctx->layer) {
                        auto it = ctx->layer->find(prop);
                        if (it != ctx->layer->end()) cur = it->second;
                    }
                    if (!read_comps(cur, tw.start))
                        for (int k = 0; k < comps; k++) tw.start[k] = 0.0;
                }
                if (fb.layer_tweens.size() <= (size_t)ctx->layer_index)
                    fb.layer_tweens.resize((size_t)ctx->layer_index + 1);
                auto &vec = fb.layer_tweens[(size_t)ctx->layer_index];
                for (LayerTween &old : vec)
                    if (old.prop == prop && !old.stopped && !old.complete_fired) old.stopped = true;
                vec.push_back(tw);
                return ScriptValue::builtin("tween:" + std::to_string(vec.back().id));
            }
            fail("unsupported engine." + fn);
            return ScriptValue();
        }
        if (obj == "thisLayer") {
            if (fn == "getAnimationLayer") {
                if (!ctx || !ctx->anims || !ctx->anim_defs) return ScriptValue();
                const double dv = arg(0);
                if (!std::isfinite(dv)) {
                    fail("getAnimationLayer needs a numeric index");
                    return ScriptValue();
                }
                const int idx = (int)dv;
                if (idx < 0 || (size_t)idx >= ctx->anims->size() || (size_t)idx >= ctx->anim_defs->size())
                    return ScriptValue();
                return ScriptValue::builtin("animLayer:" + std::to_string(idx));
            }
            fail("unsupported thisLayer." + fn);
            return ScriptValue();
        }
        const int ani = fb_anim_obj_index(obj);
        if (ani >= 0) {
            if (!ctx || !ctx->anims || !ctx->anim_defs || !ctx->puppet || (size_t)ani >= ctx->anims->size() ||
                (size_t)ani >= ctx->anim_defs->size()) {
                fail("animation layer is unavailable");
                return ScriptValue();
            }
            const PuppetMesh &mesh = *ctx->puppet;
            const PuppetAnimLayer &def = (*ctx->anim_defs)[(size_t)ani];
            PuppetAnimRuntime &rt = (*ctx->anims)[(size_t)ani];
            if (!def.statemachine.empty()) {
                auto sit = mesh.state_machines.find(def.statemachine);
                if (sit == mesh.state_machines.end()) {
                    fail("state machine missing");
                    return ScriptValue();
                }
                const SmDef &sm = sit->second;
                StatemachineRuntime *stp = fb_sm_script_state(mesh, def, rt, now);
                if (!stp) return ScriptValue();
                StatemachineRuntime &st = *stp;
                if (fn == "requestTarget") {
                    const std::string tname = args.empty() ? std::string() : to_str(args[0]);
                    if (tname.empty()) return ScriptValue::boolean(false);
                    bool tok = false;
                    for (const SmTarget &tg : sm.targets)
                        if (tg.name == tname) {
                            tok = true;
                            break;
                        }
                    if (!tok) return ScriptValue::boolean(false);
                    const SmTransition *tr = fb_sm_transition(sm, st.current, tname);
                    if (!tr) return ScriptValue::boolean(false);
                    st.from_state = st.current;
                    st.from_time = st.state_time;
                    st.current = tr->to;
                    st.state_time = 0.0;
                    st.transitioning = tr->blend > 1e-9;
                    st.blend_elapsed = 0.0;
                    st.blend_dur = tr->blend;
                    st.requested_target = tname;
                    return ScriptValue::boolean(true);
                }
                if (fn == "getState") return ScriptValue::string(st.current);
                if (fn == "getTarget") return ScriptValue::string(st.requested_target);
                if (fn == "getAvailableTargetRequests") {
                    std::vector<ScriptValue> out;
                    for (const SmTransition &tr : sm.transitions) {
                        if (tr.from != st.current || tr.on == "complete") continue;
                        bool dup = false;
                        for (const ScriptValue &sv : out)
                            if (sv.s == tr.on) {
                                dup = true;
                                break;
                            }
                        if (!dup) out.push_back(ScriptValue::string(tr.on));
                    }
                    return ScriptValue::array(std::move(out));
                }
                if (fn == "setBlendParameter") {
                    if (args.size() < 2) return ScriptValue::boolean(false);
                    const std::string pname = to_str(args[0]);
                    const SmParameter *pd = fb_sm_param(sm, pname);
                    if (!pd) return ScriptValue::boolean(false);
                    const double v = to_num(args[1]);
                    if (!std::isfinite(v)) return ScriptValue::boolean(false);
                    st.params[pname] = std::clamp(v, pd->min, pd->max);
                    return ScriptValue::boolean(true);
                }
                if (fn == "getBlendParameter") {
                    const std::string pname = args.empty() ? std::string() : to_str(args[0]);
                    const SmParameter *pd = fb_sm_param(sm, pname);
                    if (!pd) {
                        fail("unknown blend parameter '" + pname + "'");
                        return ScriptValue();
                    }
                    auto pit = st.params.find(pname);
                    return ScriptValue::number(pit != st.params.end() ? pit->second : pd->def);
                }
                if (fn == "resetBlendParameter") {
                    const std::string pname = args.empty() ? std::string() : to_str(args[0]);
                    const SmParameter *pd = fb_sm_param(sm, pname);
                    if (!pd) return ScriptValue::boolean(false);
                    st.params[pname] = pd->def;
                    return ScriptValue::boolean(true);
                }
                if (fn == "resetBlendParameters") {
                    if (sm.params.empty()) return ScriptValue::boolean(false);
                    for (const SmParameter &p : sm.params) st.params[p.name] = p.def;
                    return ScriptValue::boolean(true);
                }
            }
            const MdlClip *clip = fb_anim_clip(mesh, def);
            const double fc = clip ? (double)clip->frame_count : 0.0;
            if (fn == "play") {
                fb_anim_runtime_init(mesh, def, rt, now);
                if (!rt.playing) {
                    if (clip && clip->mode == "single" && rt.held_frame >= fc - 1e-9) rt.held_frame = 0.0;
                    rt.playing = true;
                    rt.play_t = now;
                    rt.fade_t = now;
                }
                return ScriptValue();
            }
            if (fn == "pause") {
                fb_anim_runtime_init(mesh, def, rt, now);
                if (rt.playing) {
                    rt.held_frame = fb_anim_layer_frame(mesh, def, &rt, now);
                    rt.fade_elapsed += std::max(0.0, now - rt.fade_t);
                    rt.fade_t = now;
                    rt.playing = false;
                }
                return ScriptValue();
            }
            if (fn == "stop") {
                fb_anim_runtime_init(mesh, def, rt, now);
                rt.playing = false;
                rt.held_frame = 0.0;
                rt.play_t = now;
                rt.fade_elapsed = 0.0;
                rt.fade_t = now;
                return ScriptValue();
            }
            if (fn == "setFrame") {
                const double fv = arg(0);
                if (!std::isfinite(fv)) {
                    fail("setFrame needs a numeric frame");
                    return ScriptValue();
                }
                fb_anim_runtime_init(mesh, def, rt, now);
                rt.held_frame = std::clamp(fv, 0.0, std::max(fc, 0.0));
                rt.play_t = now;
                return ScriptValue();
            }
            if (fn == "getFrame") {
                const PuppetAnimRuntime *cur = rt.controlled ? &rt : nullptr;
                return ScriptValue::number(fb_anim_layer_frame(mesh, def, cur, now));
            }
            if (fn == "isPlaying") {
                const PuppetAnimRuntime *cur = rt.controlled ? &rt : nullptr;
                const double f = fb_anim_layer_frame(mesh, def, cur, now);
                bool playing = rt.controlled ? rt.playing : true;
                if (playing && clip && clip->mode == "single" && f >= fc - 1e-9) playing = false;
                return ScriptValue::boolean(playing);
            }
            fail("unsupported animation layer method '" + fn + "'");
            return ScriptValue();
        }
        fail("unsupported call " + obj + "." + fn);
        return ScriptValue();
    }

    ScriptValue lookup_map(const std::map<std::string, ScriptValue> *m, const std::string &key) const {
        if (!m) return ScriptValue();
        auto it = m->find(key);
        return it == m->end() ? ScriptValue() : it->second;
    }

    ScriptValue get_builtin_prop(const std::string &obj, const std::string &prop) {
        if (obj == "Math") {
            if (prop == "PI") return ScriptValue::number(3.14159265358979323846);
            if (prop == "E") return ScriptValue::number(2.71828182845904523536);
            if (prop == "LN2") return ScriptValue::number(0.69314718055994530942);
            if (prop == "LN10") return ScriptValue::number(2.30258509299404568402);
            if (prop == "SQRT2") return ScriptValue::number(1.41421356237309504880);
            if (prop == "TAU") return ScriptValue::number(6.28318530717958647692);
            fail("unsupported Math." + prop);
            return ScriptValue();
        }
        if (obj == "engine") {
            if (prop == "runtime" || prop == "time") return ScriptValue::number(now);
            if (prop == "frametime") return ScriptValue::number(1.0 / 60.0);
            if (prop == "userProperties") return ScriptValue::builtin("userProperties");
            if (prop == "audio") return ScriptValue::builtin("audio");
            if (prop == "screenResolution") return ScriptValue::builtin("engine.screenResolution");
            fail("unsupported engine." + prop);
            return ScriptValue();
        }
        if (obj == "engine.screenResolution") {
            if (prop == "x") return ScriptValue::number(ctx ? ctx->view_w : 0.0);
            if (prop == "y") return ScriptValue::number(ctx ? ctx->view_h : 0.0);
            fail("unsupported engine.screenResolution." + prop);
            return ScriptValue();
        }
        if (obj == "WEMath" || obj == "module:WEMath") {
            if (prop == "deg2rad") return ScriptValue::number(3.14159265358979323846 / 180.0);
            if (prop == "rad2deg") return ScriptValue::number(180.0 / 3.14159265358979323846);
            fail("unsupported WEMath." + prop);
            return ScriptValue();
        }
        if (obj == "IEngineAnimationOptions") {
            if (prop == "EASING_LINEAR") return ScriptValue::number(0.0);
            if (prop == "EASING_EASE_IN") return ScriptValue::number(1.0);
            if (prop == "EASING_EASE_OUT") return ScriptValue::number(2.0);
            if (prop == "EASING_EASE_IN_OUT") return ScriptValue::number(3.0);
            fail("unsupported IEngineAnimationOptions." + prop);
            return ScriptValue();
        }
        if (obj == "shared") {
            /* M3.3f: cross-script shared object (starts empty on every scene open). */
            if (!ctx || !ctx->fb || !ctx->fb->shared_vars) return ScriptValue();
            const auto &m = *ctx->fb->shared_vars;
            auto it = m.find(prop);
            return it == m.end() ? ScriptValue() : it->second;
        }
        if (obj == "localStorage") {
            if (prop == "LOCATION_GLOBAL") return ScriptValue::string("global");
            if (prop == "LOCATION_SCREEN") return ScriptValue::string("screen");
            fail("unsupported localStorage." + prop);
            return ScriptValue();
        }
        if (obj == "cursorEvent") {
            if (prop == "worldPosition") return ScriptValue::builtin("cursorEvent.worldPosition");
            if (prop == "localPosition") return ScriptValue::builtin("cursorEvent.localPosition");
            fail("unsupported cursorEvent." + prop);
            return ScriptValue();
        }
        if (obj == "cursorEvent.worldPosition") {
            if (prop == "x") return ScriptValue::number(ctx ? ctx->ev_wx : 0.0);
            if (prop == "y") return ScriptValue::number(ctx ? ctx->ev_wy : 0.0);
            if (prop == "z") return ScriptValue::number(0.0);
            fail("unsupported cursorEvent.worldPosition." + prop);
            return ScriptValue();
        }
        if (obj == "cursorEvent.localPosition") {
            if (prop == "x") return ScriptValue::number(ctx ? ctx->ev_lx : 0.0);
            if (prop == "y") return ScriptValue::number(ctx ? ctx->ev_ly : 0.0);
            if (prop == "z") return ScriptValue::number(0.0);
            fail("unsupported cursorEvent.localPosition." + prop);
            return ScriptValue();
        }
        if (obj == "input") {
            if (prop == "cursorLeftDown") return ScriptValue::boolean(ctx && ctx->input_left);
            if (prop == "cursorWorldPosition") return ScriptValue::builtin("input.cursorWorldPosition");
            if (prop == "cursorScreenPosition") return ScriptValue::builtin("input.cursorScreenPosition");
            fail("unsupported input." + prop);
            return ScriptValue();
        }
        if (obj == "input.cursorWorldPosition") {
            if (prop == "x") return ScriptValue::number(ctx ? ctx->input_wx : 0.0);
            if (prop == "y") return ScriptValue::number(ctx ? ctx->input_wy : 0.0);
            if (prop == "z") return ScriptValue::number(0.0);
            fail("unsupported input.cursorWorldPosition." + prop);
            return ScriptValue();
        }
        if (obj == "input.cursorScreenPosition") {
            if (prop == "x") return ScriptValue::number(ctx ? ctx->input_sx : 0.0);
            if (prop == "y") return ScriptValue::number(ctx ? ctx->input_sy : 0.0);
            fail("unsupported input.cursorScreenPosition." + prop);
            return ScriptValue();
        }
        if (obj == "audio") {
            int idx = prop == "bass" ? 0 : prop == "mid" ? 1 : prop == "treble" ? 2 : prop == "level" ? 3 : -1;
            if (idx >= 0) return ScriptValue::number((ctx && ctx->audio) ? (*ctx->audio)[(size_t)idx] : 0.0);
            fail("unsupported audio." + prop);
            return ScriptValue();
        }
        if (obj == "changedProperties") {
            /* M3.3c: property lookup on the applyUserProperties event argument object. */
            if (!ctx) return ScriptValue();
            return lookup_map(ctx->user, prop);
        }
        if (obj == "thisLayer" || obj == "thisScene" || obj == "userProperties") {
            if (prop == "userProperties") return ScriptValue::builtin("userProperties");
            if (!ctx) return ScriptValue();
            if (obj == "thisLayer") return lookup_map(ctx->layer, prop);
            if (obj == "thisScene") return lookup_map(ctx->scene, prop);
            return lookup_map(ctx->user, prop);
        }
        const int ani = fb_anim_obj_index(obj);
        if (ani >= 0) {
            if (!ctx || !ctx->anims || !ctx->anim_defs || !ctx->puppet || (size_t)ani >= ctx->anims->size() ||
                (size_t)ani >= ctx->anim_defs->size())
                return ScriptValue();
            const PuppetAnimLayer &def = (*ctx->anim_defs)[(size_t)ani];
            const PuppetAnimRuntime &rt = (*ctx->anims)[(size_t)ani];
            const MdlClip *clip = fb_anim_clip(*ctx->puppet, def);
            const double fc = clip ? (double)clip->frame_count : 0.0;
            const double fps = clip ? (double)clip->fps : 0.0;
            const bool ctl = rt.controlled;
            if (prop == "frameCount") return ScriptValue::number(fc);
            if (prop == "fps") return ScriptValue::number(fps);
            if (prop == "duration") return ScriptValue::number(fps > 0.0 ? fc / fps : 0.0);
            if (prop == "name") return ScriptValue::string(def.name);
            if (prop == "additive") return ScriptValue::boolean(def.additive);
            if (prop == "rate") return ScriptValue::number(ctl && rt.has_rate ? rt.rate : def.rate);
            if (prop == "blend") return ScriptValue::number(ctl && rt.has_blend ? rt.blend : def.blend);
            if (prop == "visible") return ScriptValue::boolean(ctl && rt.has_visible ? rt.visible : def.visible);
            fail("unsupported animation layer property '" + prop + "'");
            return ScriptValue();
        }
        if (obj.rfind("usermod:", 0) == 0) {
            /* M3.3k: exported/global value of an imported project module (module globals map). */
            const std::string alias = obj.substr(8);
            if (rt) {
                auto mit = rt->modules.find(alias);
                if (mit != rt->modules.end() && mit->second && mit->second->rt) {
                    auto git = mit->second->rt->globals.find(prop);
                    if (git != mit->second->rt->globals.end()) return git->second;
                }
            }
            fail("unknown module export " + alias + "." + prop);
            return ScriptValue();
        }
        fail("unsupported builtin '" + obj + "'");
        return ScriptValue();
    }

    /* M3.2p: member property assignment (animation layer rate/blend/visible). */
    void set_builtin_prop(const ScriptValue &base, const std::string &prop, const ScriptValue &rhs) {
        if (base.type != ScriptValue::Builtin) {
            fail("member assignment on non-builtin");
            return;
        }
        const int ani = fb_anim_obj_index(base.s);
        if (ani < 0) {
            fail("unsupported property assignment " + base.s + "." + prop);
            return;
        }
        if (!ctx || !ctx->anims || !ctx->anim_defs || !ctx->puppet || (size_t)ani >= ctx->anims->size() ||
            (size_t)ani >= ctx->anim_defs->size()) {
            fail("animation layer is unavailable");
            return;
        }
        const PuppetMesh &mesh = *ctx->puppet;
        const PuppetAnimLayer &def = (*ctx->anim_defs)[(size_t)ani];
        PuppetAnimRuntime &rt = (*ctx->anims)[(size_t)ani];
        if (prop == "rate") {
            const double r = to_num(rhs);
            if (!std::isfinite(r)) {
                fail("rate needs a finite number");
                return;
            }
            fb_anim_runtime_init(mesh, def, rt, now);
            rt.held_frame = fb_anim_layer_frame(mesh, def, &rt, now);
            rt.play_t = now;
            rt.rate = std::clamp(r, -100.0, 100.0);
            rt.has_rate = true;
            return;
        }
        if (prop == "blend") {
            const double b = to_num(rhs);
            if (!std::isfinite(b)) {
                fail("blend needs a finite number");
                return;
            }
            fb_anim_runtime_init(mesh, def, rt, now);
            rt.held_frame = fb_anim_layer_frame(mesh, def, &rt, now);
            rt.play_t = now;
            rt.blend = std::clamp(b, 0.0, 1.0);
            rt.has_blend = true;
            return;
        }
        if (prop == "visible") {
            fb_anim_runtime_init(mesh, def, rt, now);
            rt.held_frame = fb_anim_layer_frame(mesh, def, &rt, now);
            rt.play_t = now;
            rt.visible = truthy(rhs);
            rt.has_visible = true;
            return;
        }
        fail("unsupported animation layer setting '" + prop + "'");
    }

    /* M3.3d closure creation helpers (arrow `(a) => body` / `x => body`, `function(...) { }`). */
    bool arrow_ahead() const {
        if (!is_sym("(")) return false;
        size_t j = pos + 1;
        while (j < toks->size()) {
            const JsTok &t = (*toks)[j];
            if (t.kind == JsTok::Sym && t.s == ")")
                return j + 1 < toks->size() && (*toks)[j + 1].kind == JsTok::Sym && (*toks)[j + 1].s == "=>";
            if (t.kind == JsTok::Id) {
                j++;
                continue;
            }
            if (t.kind == JsTok::Sym && t.s == ",") {
                j++;
                continue;
            }
            return false;
        }
        return false;
    }

    ScriptValue finish_arrow(std::vector<std::string> params, bool block_only) {
        auto cl = std::make_shared<JsClosure>();
        cl->params = std::move(params);
        cl->captured = vars;
        if (is_sym("{")) {
            pos++;
            const size_t start = pos;
            int depth = 1;
            while (pos < toks->size() && (*toks)[pos].kind != JsTok::End) {
                const JsTok &t = (*toks)[pos];
                if (t.kind == JsTok::Sym) {
                    if (t.s == "{") depth++;
                    else if (t.s == "}") {
                        depth--;
                        if (depth == 0) break;
                    }
                }
                pos++;
            }
            if (cur().kind == JsTok::End) {
                fail("unterminated function body");
                return ScriptValue();
            }
            cl->body.assign(toks->begin() + (ptrdiff_t)start, toks->begin() + (ptrdiff_t)pos);
            JsTok e;
            e.kind = JsTok::End;
            cl->body.push_back(e);
            pos++; /* } */
            cl->expr_body = false;
        } else {
            if (block_only) {
                fail("expected '{' after function parameters");
                return ScriptValue();
            }
            cl->expr_body = true;
            const size_t start = pos;
            int depth = 0;
            while (pos < toks->size() && (*toks)[pos].kind != JsTok::End) {
                const JsTok &t = (*toks)[pos];
                if (t.kind == JsTok::Sym) {
                    if (t.s == "(" || t.s == "[" || t.s == "{") depth++;
                    else if (t.s == ")" || t.s == "]" || t.s == "}") {
                        if (depth == 0) break;
                        depth--;
                    } else if (depth == 0 && (t.s == "," || t.s == ";")) {
                        break;
                    }
                }
                pos++;
            }
            cl->body.assign(toks->begin() + (ptrdiff_t)start, toks->begin() + (ptrdiff_t)pos);
            JsTok e;
            e.kind = JsTok::End;
            cl->body.push_back(e);
        }
        return ScriptValue::function(cl);
    }

    ScriptValue parse_arrow_paren() {
        pos++; /* ( */
        std::vector<std::string> params;
        while (!failed && !is_sym(")")) {
            if (cur().kind == JsTok::Id) params.push_back(cur().s);
            pos++;
        }
        expect_sym(")");
        if (!eat_sym("=>")) {
            fail("expected '=>'");
            return ScriptValue();
        }
        return finish_arrow(std::move(params), false);
    }

    ScriptValue primary() {
        tick();
        if (failed) return ScriptValue();
        const JsTok &t = cur();
        if (t.kind == JsTok::Num) {
            double v = t.num;
            pos++;
            return ScriptValue::number(v);
        }
        if (t.kind == JsTok::Str) {
            std::string s = t.s;
            pos++;
            return ScriptValue::string(s);
        }
        if (t.kind == JsTok::Id) {
            std::string name = t.s;
            if (name == "new") {
                /* M3.3h: `new Vec2(...)`, `new Vec3(...)`, `new Vec4(...)`. */
                pos++;
                if (cur().kind != JsTok::Id) {
                    fail("expected constructor after new");
                    return ScriptValue();
                }
                const std::string cname = cur().s;
                pos++;
                if (cname == "Vec2" || cname == "Vec3" || cname == "Vec4") {
                    if (!is_sym("(")) {
                        fail("expected '(' after new " + cname);
                        return ScriptValue();
                    }
                    std::vector<ScriptValue> args = parse_args();
                    return vec_object(cname == "Vec2" ? 2 : cname == "Vec3" ? 3 : 4, args);
                }
                fail("unsupported constructor new " + cname);
                return ScriptValue();
            }
            if (name == "function") {
                pos++; /* function */
                if (cur().kind == JsTok::Id) pos++; /* optional name */
                if (!eat_sym("(")) {
                    fail("expected '(' after function");
                    return ScriptValue();
                }
                std::vector<std::string> params;
                while (!failed && !is_sym(")")) {
                    if (cur().kind == JsTok::Id) params.push_back(cur().s);
                    else if (!is_sym(",")) {
                        fail("bad function parameter");
                        return ScriptValue();
                    }
                    pos++;
                }
                expect_sym(")");
                return finish_arrow(std::move(params), true);
            }
            if (peek().kind == JsTok::Sym && peek().s == "=>") {
                pos += 2;
                return finish_arrow({name}, false);
            }
            if (name == "true" || name == "false") {
                pos++;
                return ScriptValue::boolean(name == "true");
            }
            if (name == "null" || name == "undefined" || name == "NaN") {
                pos++;
                return name == "NaN" ? ScriptValue::number(std::nan("")) : ScriptValue();
            }
            if (name == "Math" || name == "engine" || name == "WEMath" || name == "thisLayer" ||
                name == "thisScene" || name == "userProperties" || name == "audio" || name == "input" ||
                name == "console" || name == "shared" || name == "localStorage" || name == "Vec2" ||
                name == "Vec3" || name == "Vec4" || name == "IEngineAnimationOptions" || name == "JSON") {
                pos++;
                return ScriptValue::builtin(name);
            }
            if ((name == "parseFloat" || name == "Number" || name == "parseInt") && peek().kind == JsTok::Sym &&
                peek().s == "(") {
                pos++;
                std::vector<ScriptValue> args = parse_args();
                double v = args.empty() ? std::nan("") : to_num(args[0]);
                if (name == "parseInt" && std::isfinite(v)) v = std::trunc(v);
                return ScriptValue::number(v);
            }
            if ((name == "isNaN") && peek().kind == JsTok::Sym && peek().s == "(") {
                pos++;
                std::vector<ScriptValue> args = parse_args();
                double v = args.empty() ? std::nan("") : to_num(args[0]);
                return ScriptValue::boolean(std::isnan(v));
            }
            pos++;
            return get_var(name);
        }
        if (is_sym("{")) {
            /* M3.3h: object literal { key: value, ... } (string keys allowed). */
            pos++;
            auto m = std::make_shared<std::map<std::string, ScriptValue>>();
            if (!is_sym("}")) {
                while (err.empty()) {
                    if (cur().kind != JsTok::Id && cur().kind != JsTok::Str) {
                        fail("expected object key");
                        break;
                    }
                    const std::string key = cur().s;
                    pos++;
                    if (!expect_sym(":")) break;
                    (*m)[key] = expr();
                    if (!err.empty()) break;
                    if (eat_sym(",")) {
                        if (is_sym("}")) break;
                        continue;
                    }
                    break;
                }
                expect_sym("}");
            } else {
                pos++;
            }
            return ScriptValue::object(std::move(m));
        }
        if (arrow_ahead()) return parse_arrow_paren();
        if (eat_sym("(")) {
            ScriptValue v = expr();
            expect_sym(")");
            return v;
        }
        if (eat_sym("[")) {
            std::vector<ScriptValue> arr;
            if (!eat_sym("]")) {
                while (!failed) {
                    arr.push_back(expr());
                    if (eat_sym(",")) continue;
                    expect_sym("]");
                    break;
                }
            }
            return ScriptValue::array(std::move(arr));
        }
        fail("unexpected token '" + (t.kind == JsTok::Sym || t.kind == JsTok::Id ? t.s : std::string("?")) + "'");
        return ScriptValue();
    }

    ScriptValue postfix() {
        if (cur().kind == JsTok::Id && peek().kind == JsTok::Sym && (peek().s == "++" || peek().s == "--")) {
            std::string name = cur().s;
            bool inc = peek().s == "++";
            pos += 2;
            double old = to_num(get_var(name));
            *slot(name) = ScriptValue::number(old + (inc ? 1.0 : -1.0));
            return ScriptValue::number(old);
        }
        std::string lval;
        if (cur().kind == JsTok::Id) lval = cur().s;
        ScriptValue base = primary();
        bool var_source = !lval.empty() && (vars.count(lval) != 0 || (globals && globals->count(lval) != 0));
        while (!failed) {
            if (eat_sym(".")) {
                if (cur().kind != JsTok::Id) {
                    fail("expected property name");
                    break;
                }
                std::string prop = cur().s;
                pos++;
                if (base.type == ScriptValue::Arr && prop == "length") {
                    base = ScriptValue::number((double)base.arr.size());
                    var_source = false;
                    continue;
                }
                if (base.type == ScriptValue::Str && prop == "length") {
                    base = ScriptValue::number((double)base.s.size());
                    var_source = false;
                    continue;
                }
                if (base.type == ScriptValue::Arr && (prop == "x" || prop == "y" || prop == "z" || prop == "w")) {
                    const size_t ai = prop == "x" ? 0 : prop == "y" ? 1 : prop == "z" ? 2 : 3;
                    base = ai < base.arr.size() ? base.arr[ai] : ScriptValue();
                    var_source = false;
                    continue;
                }
                if (base.type == ScriptValue::Obj && base.obj) {
                    /* M3.3h: plain object / VecN member read (missing keys -> undefined). */
                    auto oit = base.obj->find(prop);
                    base = oit == base.obj->end() ? ScriptValue() : oit->second;
                    var_source = false;
                    continue;
                }
                if ((base.type == ScriptValue::Arr || base.type == ScriptValue::Str) && is_sym("(")) {
                    /* M3.3j: array/string method call (mutating methods write back to the variable). */
                    std::vector<ScriptValue> args = parse_args();
                    bool handled = false;
                    base = call_value_method(std::move(base), prop, args, var_source ? lval : std::string(), handled);
                    var_source = false;
                    if (handled) continue;
                    fail("unsupported method '" + prop + "'");
                    break;
                }
                if (base.type != ScriptValue::Builtin) {
                    fail("property access on non-builtin ('." + prop + "')");
                    break;
                }
                if (is_sym("(")) {
                    std::vector<ScriptValue> args = parse_args();
                    base = call_builtin(base.s, prop, args);
                } else {
                    base = get_builtin_prop(base.s, prop);
                }
                var_source = false;
            } else if (eat_sym("[")) {
                ScriptValue idx = expr();
                expect_sym("]");
                double iv = to_num(idx);
                if (base.type == ScriptValue::Builtin && idx.type == ScriptValue::Str) {
                    if (base.s == "userProperties") base = lookup_map(ctx ? ctx->user : nullptr, idx.s);
                    else if (base.s == "changedProperties") base = lookup_map(ctx ? ctx->user : nullptr, idx.s);
                    else if (base.s == "shared") {
                        if (ctx && ctx->fb && ctx->fb->shared_vars) {
                            auto it = ctx->fb->shared_vars->find(idx.s);
                            base = it == ctx->fb->shared_vars->end() ? ScriptValue() : it->second;
                        } else
                            base = ScriptValue();
                    }
                    else if (base.s == "thisLayer") base = lookup_map(ctx ? ctx->layer : nullptr, idx.s);
                    else if (base.s == "thisScene") base = lookup_map(ctx ? ctx->scene : nullptr, idx.s);
                    else if (base.s == "audio") {
                        const std::string &k = idx.s;
                        int ai = k == "bass" ? 0 : k == "mid" ? 1 : k == "treble" ? 2 : k == "level" ? 3 : -1;
                        base = ScriptValue::number((ai >= 0 && ctx && ctx->audio) ? (*ctx->audio)[(size_t)ai] : 0.0);
                    } else base = ScriptValue();
                } else if (base.type == ScriptValue::Arr && std::isfinite(iv)) {
                    int i = (int)iv;
                    base = (i >= 0 && i < (int)base.arr.size()) ? base.arr[(size_t)i] : ScriptValue();
                } else if (base.type == ScriptValue::Str && std::isfinite(iv)) {
                    int i = (int)iv;
                    base = (i >= 0 && i < (int)base.s.size()) ? ScriptValue::string(base.s.substr((size_t)i, 1))
                                                              : ScriptValue();
                } else {
                    base = ScriptValue();
                }
                var_source = false;
            } else if (is_sym("(")) {
                if (base.type == ScriptValue::Func) {
                    /* M3.3d: call a closure value (e.g. timer callback variable). */
                    std::vector<ScriptValue> args = parse_args();
                    base = call_closure(base, args);
                } else if (base.type == ScriptValue::Builtin &&
                           (base.s.rfind("timer:", 0) == 0 || base.s.rfind("tween:", 0) == 0)) {
                    /* M3.3d/i: calling a timer cancel or engine.animate stop function. */
                    (void)parse_args();
                    const int id = std::atoi(base.s.c_str() + 6);
                    if (base.s.rfind("timer:", 0) == 0) {
                        if (rt) {
                            for (ScriptTimer &tm : rt->timers)
                                if (tm.id == id) tm.active = false;
                        }
                    } else if (ctx && ctx->fb) {
                        for (auto &vec : ctx->fb->layer_tweens)
                            for (LayerTween &tw : vec)
                                if (tw.id == id) tw.stopped = true;
                    }
                    base = ScriptValue();
                } else if (base.type == ScriptValue::Builtin &&
                           (base.s == "Vec2" || base.s == "Vec3" || base.s == "Vec4")) {
                    /* M3.3h: Vec2(...)/Vec3(...)/Vec4(...) call form without `new`. */
                    std::vector<ScriptValue> args = parse_args();
                    base = call_builtin(base.s, "", args);
                } else {
                    fail("unsupported function call");
                    break;
                }
            } else {
                break;
            }
        }
        return base;
    }

    ScriptValue unary() {
        tick();
        if (is_sym("!")) {
            pos++;
            return ScriptValue::boolean(!truthy(unary()));
        }
        if (is_sym("-")) {
            pos++;
            return ScriptValue::number(-to_num(unary()));
        }
        if (is_sym("+")) {
            pos++;
            return ScriptValue::number(to_num(unary()));
        }
        if (is_sym("++") || is_sym("--")) {
            bool inc = cur().s == "++";
            pos++;
            if (cur().kind == JsTok::Id) {
                std::string name = cur().s;
                pos++;
                double v = to_num(get_var(name)) + (inc ? 1.0 : -1.0);
                *slot(name) = ScriptValue::number(v);
                return ScriptValue::number(v);
            }
            fail("++/-- needs a variable");
            return ScriptValue();
        }
        return postfix();
    }

    ScriptValue multiplicative() {
        ScriptValue v = unary();
        while (!failed && cur().kind == JsTok::Sym && (cur().s == "*" || cur().s == "/" || cur().s == "%")) {
            std::string op = cur().s;
            pos++;
            ScriptValue r = unary();
            v = binary(op, v, r);
        }
        return v;
    }
    ScriptValue additive() {
        ScriptValue v = multiplicative();
        while (!failed && cur().kind == JsTok::Sym && (cur().s == "+" || cur().s == "-")) {
            std::string op = cur().s;
            pos++;
            ScriptValue r = multiplicative();
            v = binary(op, v, r);
        }
        return v;
    }
    ScriptValue relational() {
        ScriptValue v = additive();
        while (!failed && cur().kind == JsTok::Sym &&
               (cur().s == "<" || cur().s == "<=" || cur().s == ">" || cur().s == ">=")) {
            std::string op = cur().s;
            pos++;
            ScriptValue r = additive();
            v = binary(op, v, r);
        }
        return v;
    }
    ScriptValue equality() {
        ScriptValue v = relational();
        while (!failed && cur().kind == JsTok::Sym &&
               (cur().s == "==" || cur().s == "!=" || cur().s == "===" || cur().s == "!==")) {
            std::string op = cur().s;
            pos++;
            ScriptValue r = relational();
            v = binary(op, v, r);
        }
        return v;
    }
    ScriptValue logical_and() {
        ScriptValue v = equality();
        while (!failed && is_sym("&&")) {
            pos++;
            ScriptValue r = equality();
            v = truthy(v) ? r : v;
        }
        return v;
    }
    ScriptValue logical_or() {
        ScriptValue v = logical_and();
        while (!failed && is_sym("||")) {
            pos++;
            ScriptValue r = logical_and();
            v = truthy(v) ? v : r;
        }
        return v;
    }
    ScriptValue ternary() {
        ScriptValue c = logical_or();
        if (!failed && is_sym("?")) {
            pos++;
            ScriptValue a = assignment();
            expect_sym(":");
            ScriptValue b = assignment();
            return truthy(c) ? a : b;
        }
        return c;
    }
    ScriptValue assignment() {
        tick();
        if (cur().kind == JsTok::Id && peek(1).kind == JsTok::Sym && peek(1).s == "." &&
            peek(2).kind == JsTok::Id && peek(3).kind == JsTok::Sym &&
            (peek(3).s == "=" || peek(3).s == "+=" || peek(3).s == "-=" || peek(3).s == "*=" || peek(3).s == "/=" ||
             peek(3).s == "%=")) {
            std::string objname = cur().s;
            const std::string op = peek(3).s;
            const bool compound = op != "=";
            pos++; /* object variable */
            pos++; /* . */
            std::string prop = cur().s;
            pos++; /* property name */
            pos++; /* op */
            ScriptValue rhs = assignment();
            if (objname == "shared") {
                /* M3.3f: shared.<prop> = value (and compound ops) writes the scene-shared map. */
                if (!ctx || !ctx->fb || !ctx->fb->shared_vars) {
                    fail("shared unavailable");
                    return ScriptValue();
                }
                auto &m = *ctx->fb->shared_vars;
                ScriptValue val = rhs;
                if (compound) {
                    auto it = m.find(prop);
                    ScriptValue oldv = it == m.end() ? ScriptValue() : it->second;
                    val = binary(op.substr(0, 1), oldv, rhs);
                }
                m[prop] = val;
                return val;
            }
            ScriptValue base = get_var(objname);
            if (base.type == ScriptValue::Obj && base.obj) {
                /* M3.3h: object member write (reference semantics via shared map). */
                ScriptValue val = rhs;
                if (compound) {
                    auto oit = base.obj->find(prop);
                    ScriptValue oldv = oit == base.obj->end() ? ScriptValue() : oit->second;
                    val = binary(op.substr(0, 1), oldv, rhs);
                }
                (*base.obj)[prop] = val;
                return val;
            }
            if (base.type == ScriptValue::Arr && (prop == "x" || prop == "y" || prop == "z" || prop == "w")) {
                /* M3.3b: Vec-like array element assignment (value.x = ... on layer scripts). */
                const size_t ai = prop == "x" ? 0 : prop == "y" ? 1 : prop == "z" ? 2 : 3;
                if (base.arr.size() <= ai) base.arr.resize(ai + 1);
                ScriptValue oldv = base.arr[ai];
                base.arr[ai] = compound ? binary(op.substr(0, 1), oldv, rhs) : rhs;
                *slot(objname) = base;
                return base.arr[ai];
            }
            if (compound) {
                fail("compound assignment on non-shared property");
                return ScriptValue();
            }
            set_builtin_prop(base, prop, rhs);
            return rhs;
        }
        if (cur().kind == JsTok::Id && peek().kind == JsTok::Sym &&
            (peek().s == "=" || peek().s == "+=" || peek().s == "-=" || peek().s == "*=" || peek().s == "/=" ||
             peek().s == "%=")) {
            std::string name = cur().s;
            std::string op = peek().s;
            pos += 2;
            ScriptValue rhs = assignment();
            if (op == "=") {
                *slot(name) = rhs;
                return rhs;
            }
            ScriptValue old = get_var(name);
            ScriptValue out = binary(op.substr(0, 1), old, rhs);
            *slot(name) = out;
            return out;
        }
        return ternary();
    }
    ScriptValue expr() { return assignment(); }

    void skip_stmt() {
        if (is_sym("{")) {
            int depth = 0;
            while (cur().kind != JsTok::End) {
                if (is_sym("{")) depth++;
                else if (is_sym("}")) {
                    depth--;
                    pos++;
                    if (depth == 0) return;
                    continue;
                }
                pos++;
            }
            return;
        }
        int par = 0, br = 0, brc = 0;
        while (cur().kind != JsTok::End) {
            if (cur().kind == JsTok::Sym) {
                const std::string &s = cur().s;
                if (s == "(") par++;
                else if (s == ")") {
                    if (par == 0) return;
                    par--;
                } else if (s == "[") br++;
                else if (s == "]") br--;
                else if (s == "{") brc++;
                else if (s == "}") {
                    if (brc == 0 && par == 0) return;
                    brc--;
                } else if (s == ";" && par == 0 && br == 0 && brc == 0) {
                    pos++;
                    return;
                }
            }
            pos++;
        }
    }

    void exec_decl() {
        /* current token is let/const/var */
        pos++;
        while (!failed) {
            if (cur().kind != JsTok::Id) {
                fail("expected variable name");
                return;
            }
            std::string name = cur().s;
            pos++;
            ScriptValue *sl = slot(name);
            if (eat_sym("=")) {
                ScriptValue v = assignment();
                *sl = v;
            } else {
                *sl = ScriptValue();
            }
            if (eat_sym(",")) continue;
            expect_sym(";");
            break;
        }
    }

    enum Flow { FlNormal, FlBreak, FlContinue, FlReturn };

    Flow exec_block(ScriptValue &ret, bool &closed) {
        closed = false;
        expect_sym("{");
        while (!failed && !is_sym("}") && cur().kind != JsTok::End) {
            Flow f = exec_stmt(ret);
            if (f != FlNormal) return f;
        }
        if (failed) return FlNormal;
        if (eat_sym("}")) closed = true;
        else fail("expected '}'");
        return FlNormal;
    }

    Flow exec_stmt(ScriptValue &ret) {
        tick();
        if (failed) return FlNormal;
        if (eat_sym(";")) return FlNormal;
        if (is_sym("{")) {
            bool closed = false;
            Flow f = exec_block(ret, closed);
            return f;
        }
        if (is_id("let") || is_id("const") || is_id("var")) {
            exec_decl();
            return FlNormal;
        }
        if (is_id("return")) {
            pos++;
            if (eat_sym(";")) {
                ret = ScriptValue();
                return FlReturn;
            }
            if (is_sym("}") || cur().kind == JsTok::End) {
                ret = ScriptValue();
                return FlReturn;
            }
            ret = expr();
            (void)eat_sym(";");
            return FlReturn;
        }
        if (is_id("if")) {
            pos++;
            expect_sym("(");
            ScriptValue c = expr();
            expect_sym(")");
            if (failed) return FlNormal;
            if (truthy(c)) {
                Flow f = exec_stmt(ret);
                if (f != FlNormal) return f;
                if (is_id("else")) {
                    pos++;
                    skip_stmt();
                }
                return FlNormal;
            }
            skip_stmt();
            if (is_id("else")) {
                pos++;
                return exec_stmt(ret);
            }
            return FlNormal;
        }
        if (is_id("while")) {
            pos++;
            expect_sym("(");
            size_t cond_start = pos;
            (void)expr();
            expect_sym(")");
            size_t body_start = pos;
            int guard = 0;
            while (!failed) {
                if (++guard > 100000) {
                    fail("loop limit");
                    break;
                }
                pos = cond_start;
                ScriptValue c = expr();
                if (!truthy(c)) break;
                pos = body_start;
                Flow f = exec_stmt(ret);
                if (f == FlReturn) return f;
                if (f == FlBreak) break;
            }
            if (failed) return FlNormal;
            pos = body_start;
            skip_stmt();
            return FlNormal;
        }
        if (is_id("for")) {
            pos++;
            expect_sym("(");
            if (is_sym(";")) {
                pos++;
            } else if (is_id("let") || is_id("const") || is_id("var")) {
                exec_decl();
            } else {
                (void)expr();
                expect_sym(";");
            }
            size_t cond_start = pos;
            bool empty_cond = is_sym(";");
            if (!empty_cond) (void)expr();
            expect_sym(";");
            size_t step_start = pos;
            int depth = 0;
            size_t j = step_start;
            while (j < toks->size() && (*toks)[j].kind != JsTok::End) {
                const JsTok &t = (*toks)[j];
                if (t.kind == JsTok::Sym) {
                    if (t.s == "(" || t.s == "[" || t.s == "{") depth++;
                    else if (t.s == ")" || t.s == "]" || t.s == "}") {
                        if (depth == 0 && t.s == ")") break;
                        depth--;
                    }
                }
                j++;
            }
            if (j >= toks->size() || (*toks)[j].kind == JsTok::End) {
                fail("unterminated for header");
                return FlNormal;
            }
            bool has_step = !(step_start == j || ((*toks)[step_start].kind == JsTok::Sym && (*toks)[step_start].s == ")"));
            size_t body_start = j + 1;
            int guard = 0;
            while (!failed) {
                if (++guard > 100000) {
                    fail("loop limit");
                    break;
                }
                bool ok = true;
                if (!empty_cond) {
                    pos = cond_start;
                    ScriptValue c = expr();
                    ok = truthy(c);
                }
                if (!ok) break;
                pos = body_start;
                Flow f = exec_stmt(ret);
                if (f == FlReturn) return f;
                if (f == FlBreak) break;
                if (has_step) {
                    pos = step_start;
                    (void)expr();
                }
            }
            if (failed) return FlNormal;
            pos = body_start;
            skip_stmt();
            return FlNormal;
        }
        if (is_id("break")) {
            pos++;
            (void)eat_sym(";");
            return FlBreak;
        }
        if (is_id("continue")) {
            pos++;
            (void)eat_sym(";");
            return FlContinue;
        }
        (void)expr();
        (void)eat_sym(";");
        return FlNormal;
    }
};

/* M3.3d: invocation of a closure value (arrow / function expression) with shared module globals. */
static bool fb_js_invoke(const JsClosure &cl, const std::vector<ScriptValue> &args, const ScriptCtx *ctx, double now,
                         ScriptRuntime *rt, std::map<std::string, ScriptValue> *globals, ScriptValue &ret,
                         std::string &err) {
    JsInterp in;
    in.toks = &cl.body;
    in.now = now;
    in.ctx = ctx;
    in.rt = rt;
    in.globals = globals;
    in.module_scope = false;
    in.vars = cl.captured;
    for (size_t i = 0; i < cl.params.size(); i++)
        in.vars[cl.params[i]] = i < args.size() ? args[i] : ScriptValue();
    JsInterp::Flow flow = JsInterp::FlNormal;
    if (cl.expr_body) {
        ret = in.expr();
    } else {
        while (!in.failed && in.cur().kind != JsTok::End) {
            flow = in.exec_stmt(ret);
            if (flow == JsInterp::FlReturn) break;
            if (flow == JsInterp::FlBreak || flow == JsInterp::FlContinue) break;
        }
    }
    if (in.failed) {
        err = in.err;
        return false;
    }
    if (flow == JsInterp::FlBreak || flow == JsInterp::FlContinue) {
        err = "bad control flow";
        return false;
    }
    return true;
}

ScriptValue JsInterp::call_closure(const ScriptValue &fnv, const std::vector<ScriptValue> &args) {
    if (fnv.type != ScriptValue::Func || !fnv.fn) {
        fail("not a function");
        return ScriptValue();
    }
    ScriptValue ret;
    std::string err;
    if (!fb_js_invoke(*fnv.fn, args, ctx, now, rt, globals, ret, err)) {
        if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "script error: %s\n", err.c_str());
        fail("callback error: " + err);
        return ScriptValue();
    }
    return ret;
}

/* M3.3c: executes one script body with fresh locals seeded by `seed` and the persistent module
 * globals from ps.rt. `module_scope` routes top-level declarations into the globals map. */
static bool fb_js_run_body(const PropScript &ps, const std::vector<JsTok> &toks, double now, const ScriptCtx *ctx,
                           std::map<std::string, ScriptValue> seed, bool module_scope, bool require_return,
                           ScriptValue &ret) {
    if (!ps.rt || toks.empty()) return false;
    JsInterp in;
    in.toks = &toks;
    in.now = now;
    in.ctx = ctx;
    in.rt = ps.rt.get();
    in.globals = &ps.rt->globals;
    in.module_scope = module_scope;
    in.vars = std::move(seed);
    JsInterp::Flow flow = JsInterp::FlNormal;
    while (!in.failed && in.cur().kind != JsTok::End) {
        flow = in.exec_stmt(ret);
        if (flow == JsInterp::FlReturn) break;
        if (flow == JsInterp::FlBreak || flow == JsInterp::FlContinue) break;
    }
    if (in.failed) {
        if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "script error: %s\n", in.err.c_str());
        return false;
    }
    if (flow == JsInterp::FlBreak || flow == JsInterp::FlContinue) return false;
    if (require_return && flow != JsInterp::FlReturn) return false;
    return true;
}

/* M3.3k: binds all named top-level functions of a program as callable closures in `globals`. */
static void fb_js_bind_funcs(const ScriptProgram &prog, std::map<std::string, ScriptValue> &globals) {
    for (const auto &kv : prog.funcs) {
        auto cl = std::make_shared<JsClosure>();
        cl->body = kv.second.body;
        cl->params = kv.second.params;
        cl->expr_body = false;
        globals[kv.first] = ScriptValue::function(cl);
    }
}

/* M3.3k: instantiates an imported project module: binds its own imports (builtins / nested user
 * modules) and functions, then runs its top-level statements once in its own runtime/globals. */
static bool fb_module_run(const std::shared_ptr<ScriptModuleInst> &inst, double now, const ScriptCtx *ctx,
                          int depth = 0) {
    if (!inst || !inst->prog || !inst->rt) return false;
    ScriptProgram &mp = *inst->prog;
    ScriptRuntime &mrt = *inst->rt;
    for (const auto &im : mp.imports) {
        auto um = mp.user_modules.find(im.first);
        if (um != mp.user_modules.end() && um->second) {
            if (depth > 8) return false;
            auto sub = std::make_shared<ScriptModuleInst>();
            sub->prog = um->second;
            sub->rt = std::make_shared<ScriptRuntime>();
            mrt.globals[im.first] = ScriptValue::builtin("usermod:" + im.first);
            mrt.modules[im.first] = sub;
            if (!fb_module_run(sub, now, ctx, depth + 1)) return false;
        } else {
            mrt.globals[im.first] = ScriptValue::builtin("module:" + im.second);
        }
    }
    fb_js_bind_funcs(mp, mrt.globals);
    if (mp.top.empty()) return true;
    JsInterp in;
    in.toks = &mp.top;
    in.now = now;
    in.ctx = ctx;
    in.rt = &mrt;
    in.globals = &mrt.globals;
    in.module_scope = true;
    ScriptValue ret;
    while (!in.failed && in.cur().kind != JsTok::End) {
        JsInterp::Flow flow = in.exec_stmt(ret);
        if (flow == JsInterp::FlReturn || flow == JsInterp::FlBreak || flow == JsInterp::FlContinue) break;
    }
    if (in.failed) {
        if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "script error: %s\n", in.err.c_str());
        return false;
    }
    return true;
}

/* M3.3c: one-shot lifecycle in WE order: module top-level, init(), applyUserProperties(all). */
static bool fb_script_lifecycle(const PropScript &ps, double now, const ScriptCtx *ctx) {
    if (!ps.prog || !ps.rt) return false;
    ScriptRuntime &rt = *ps.rt;
    if (rt.failed) return false;
    ScriptValue dummy;
    if (!rt.loaded) {
        rt.loaded = true;
        /* M3.3g/k: imported modules are bound as globals for this script instance. */
        for (const auto &im : ps.prog->imports) {
            auto um = ps.prog->user_modules.find(im.first);
            if (um != ps.prog->user_modules.end() && um->second) {
                auto inst = std::make_shared<ScriptModuleInst>();
                inst->prog = um->second;
                inst->rt = std::make_shared<ScriptRuntime>();
                rt.globals[im.first] = ScriptValue::builtin("usermod:" + im.first);
                rt.modules[im.first] = inst;
                if (!fb_module_run(inst, now, ctx)) {
                    rt.failed = true;
                    return false;
                }
            } else {
                rt.globals[im.first] = ScriptValue::builtin("module:" + im.second);
            }
        }
        fb_js_bind_funcs(*ps.prog, rt.globals);
        if (!fb_js_run_body(ps, ps.prog->top, now, ctx, {}, true, false, dummy)) {
            rt.failed = true;
            return false;
        }
    }
    if (!rt.init_done) {
        rt.init_done = true;
        if (!ps.prog->init.body.empty() &&
            !fb_js_run_body(ps, ps.prog->init.body, now, ctx, {}, false, false, dummy)) {
            rt.failed = true;
            return false;
        }
    }
    if (!rt.apply_user_done) {
        rt.apply_user_done = true;
        if (!ps.prog->apply_user.body.empty()) {
            std::map<std::string, ScriptValue> seed;
            seed[ps.prog->apply_param.empty() ? "changedUserProperties" : ps.prog->apply_param] =
                ScriptValue::builtin("changedProperties");
            if (!fb_js_run_body(ps, ps.prog->apply_user.body, now, ctx, std::move(seed), false, false, dummy)) {
                rt.failed = true;
                return false;
            }
        }
    }
    return true;
}

/* M3.3d: fires due setTimeout/setInterval callbacks on the scene clock (max 16 per pump). */
static bool fb_script_timers(const PropScript &ps, double now, const ScriptCtx *ctx) {
    if (!ps.rt) return false;
    ScriptRuntime &rt = *ps.rt;
    int fired = 0;
    for (size_t i = 0; i < rt.timers.size() && fired < 16; i++) {
        ScriptTimer &tm = rt.timers[i];
        while (tm.active && now + 1e-9 >= tm.due && fired < 16) {
            if (tm.interval) tm.due += tm.delay;
            else tm.active = false;
            fired++;
            if (tm.callback.type != ScriptValue::Func || !tm.callback.fn) {
                tm.active = false;
                continue;
            }
            ScriptValue ret;
            std::string err;
            if (!fb_js_invoke(*tm.callback.fn, {}, ctx, now, &rt, &rt.globals, ret, err)) {
                if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "script timer error: %s\n", err.c_str());
                rt.failed = true;
                return false;
            }
        }
    }
    return true;
}

/* Lifecycle + due timers; used before update() and before cursor event handlers. */
static bool fb_script_pump(const PropScript &ps, double now, const ScriptCtx *ctx) {
    if (!fb_script_lifecycle(ps, now, ctx)) return false;
    return fb_script_timers(ps, now, ctx);
}

static bool fb_script_eval(const PropScript &ps, const ScriptValue &arg, double now, ScriptValue &out,
                            const ScriptCtx *ctx = nullptr) {
    if (!ps.prog || !ps.rt) return false;
    if (!fb_script_pump(ps, now, ctx)) return false;
    if (ps.prog->body.empty()) return false;
    std::map<std::string, ScriptValue> seed;
    seed["value"] = arg;
    if (ctx && ctx->user) {
        for (const auto &kv : *ctx->user) seed[kv.first] = kv.second;
    }
    for (const auto &p : ps.props) {
        if (!p.user.empty() && ctx && ctx->user) {
            auto it = ctx->user->find(p.user);
            if (it != ctx->user->end()) {
                seed[p.name] = it->second;
                continue;
            }
        }
        seed[p.name] = p.value;
    }
    ScriptValue ret;
    if (!fb_js_run_body(ps, ps.prog->body, now, ctx, std::move(seed), false, true, ret)) return false;
    if (ret.type == ScriptValue::Undef) return false;
    out = ret;
    return true;
}

static bool fb_script_to_num(const ScriptValue &v, double &out) {
    switch (v.type) {
    case ScriptValue::Num:
        if (!std::isfinite(v.num)) return false;
        out = v.num;
        return true;
    case ScriptValue::Bool:
        out = v.b ? 1.0 : 0.0;
        return true;
    case ScriptValue::Str: {
        char *e = nullptr;
        double n = std::strtod(v.s.c_str(), &e);
        if (e == v.s.c_str() || !std::isfinite(n)) return false;
        while (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') ++e;
        if (*e) return false;
        out = n;
        return true;
    }
    case ScriptValue::Arr: {
        if (v.arr.size() != 1) return false;
        return fb_script_to_num(v.arr[0], out);
    }
    default: return false;
    }
}

static bool fb_script_to_vec(const ScriptValue &v, double *out, int n) {
    if (v.type == ScriptValue::Obj && v.obj) {
        /* M3.3h: Vec2/Vec3/Vec4 or plain {x,y,z} objects convert to component vectors. */
        static const char *keys[4] = {"x", "y", "z", "w"};
        for (int k = 0; k < n && k < 4; k++) {
            auto it = v.obj->find(keys[k]);
            if (it == v.obj->end()) return false;
            if (!fb_script_to_num(it->second, out[k])) return false;
        }
        return true;
    }
    if (v.type == ScriptValue::Arr) {
        if (v.arr.empty()) return false;
        std::vector<double> vals;
        for (const ScriptValue &e : v.arr) {
            double d = 0.0;
            if (!fb_script_to_num(e, d)) return false;
            vals.push_back(d);
        }
        for (int k = 0; k < n; k++) out[k] = k < (int)vals.size() ? vals[(size_t)k] : vals.back();
        return true;
    }
    if (v.type == ScriptValue::Str) {
        double t[4] = {0, 0, 0, 0};
        const char *p = v.s.c_str();
        int got = 0;
        while (*p && got < 4) {
            while (*p == ' ' || *p == '\t' || *p == ',') ++p;
            if (!*p) break;
            char *e = nullptr;
            double d = std::strtod(p, &e);
            if (e == p || !std::isfinite(d)) return false;
            t[got++] = d;
            p = e;
        }
        if (got == 0) return false;
        for (int k = 0; k < n; k++) out[k] = k < got ? t[k] : t[got - 1];
        return true;
    }
    double s = 0.0;
    if (!fb_script_to_num(v, s)) return false;
    for (int k = 0; k < n; k++) out[k] = s;
    return true;
}

static bool fb_script_truthy(const ScriptValue &v, bool &out) {
    switch (v.type) {
    case ScriptValue::Num:
        if (!std::isfinite(v.num)) return false;
        out = v.num != 0.0;
        return true;
    case ScriptValue::Bool: out = v.b; return true;
    case ScriptValue::Str: out = !v.s.empty(); return true;
    case ScriptValue::Arr: out = !v.arr.empty(); return true;
    case ScriptValue::Obj: out = v.obj != nullptr; return true;
    case ScriptValue::Func: out = v.fn != nullptr; return true;
    default: return false;
    }
}

/* Applies script-bound properties (after timelines) to the evaluated layer copy. */
static void fb_script_layer_props(const Layer &L, std::map<std::string, ScriptValue> &lp) {
    lp.clear();
    lp["origin"] = ScriptValue::array({ScriptValue::number(L.lx), ScriptValue::number(L.ly), ScriptValue::number(0.0)});
    lp["scale"] = ScriptValue::array({ScriptValue::number(L.sx), ScriptValue::number(L.sy), ScriptValue::number(1.0)});
    lp["angles"] = ScriptValue::array({ScriptValue::number(0.0), ScriptValue::number(0.0), ScriptValue::number(L.angle)});
    lp["size"] = ScriptValue::array({ScriptValue::number(L.w), ScriptValue::number(L.h), ScriptValue::number(0.0)});
    lp["alpha"] = ScriptValue::number(L.alpha);
    lp["color"] = ScriptValue::array({ScriptValue::number(L.cr), ScriptValue::number(L.cg), ScriptValue::number(L.cb)});
    lp["brightness"] = ScriptValue::number(L.brightness);
    lp["visible"] = ScriptValue::boolean(L.visible_default);
    lp["label"] = ScriptValue::string(L.label);
    lp["parallaxDepth"] = ScriptValue::array(
        {ScriptValue::number(L.parallax_x), ScriptValue::number(L.parallax_y), ScriptValue::number(0.0)});
}

static void fb_script_scene_props(const FbScene &sc, double t, std::map<std::string, ScriptValue> &sp) {
    sp.clear();
    sp["width"] = ScriptValue::number(sc.ortho_w);
    sp["height"] = ScriptValue::number(sc.ortho_h);
    sp["clearColor"] = ScriptValue::array(
        {ScriptValue::number(sc.clear_r), ScriptValue::number(sc.clear_g), ScriptValue::number(sc.clear_b)});
    sp["time"] = ScriptValue::number(t);
    sp["runtime"] = ScriptValue::number(t);
}

static const std::array<double, 4> &fb_audio_view(const FbScene &sc) {
    for (int i = 0; i < 4; i++) sc.audio_view[(size_t)i] = (double)sc.audio_bands[i].load(std::memory_order_relaxed);
    return sc.audio_view;
}

static ScriptCtx fb_make_script_ctx(const FbScene &sc, const Layer &L, double t,
                                   std::map<std::string, ScriptValue> &lp,
                                   std::map<std::string, ScriptValue> &sp,
                                   std::vector<PuppetAnimRuntime> *anims = nullptr, int layer_index = -1) {
    fb_script_layer_props(L, lp);
    fb_script_scene_props(sc, t, sp);
    ScriptCtx c;
    c.layer_index = layer_index;
    c.user = &sc.user_props;
    c.layer = &lp;
    c.scene = &sp;
    c.audio = &fb_audio_view(sc);
    c.input_sx = sc.input_screen_x;
    c.input_sy = sc.input_screen_y;
    c.input_wx = sc.input_world_x;
    c.input_wy = sc.input_world_y;
    c.input_left = sc.input_left_down;
    c.view_w = sc.view_w;
    c.view_h = sc.view_h;
    c.ev_wx = sc.ev_wx;
    c.ev_wy = sc.ev_wy;
    c.ev_lx = sc.ev_lx;
    c.ev_ly = sc.ev_ly;
    c.fb = const_cast<FbScene *>(&sc);
    if (anims && L.kind == LayerKind::Puppet && L.puppet) {
        c.anims = anims;
        c.anim_defs = &L.puppet_layers;
        c.puppet = L.puppet.get();
    }
    return c;
}

static void fb_eval_scripts(const FbScene &sc, const Layer &base, Layer &out, double t,
                            std::vector<PuppetAnimRuntime> *anims = nullptr, int layer_index = -1) {
    ScriptValue r;
    double v[3];
    std::map<std::string, ScriptValue> lp, sp;
    ScriptCtx ctx = fb_make_script_ctx(sc, base, t, lp, sp, anims, layer_index);
    if (base.sc_origin.has()) {
        ScriptValue arg = ScriptValue::array({ScriptValue::number(base.lx), ScriptValue::number(base.ly),
                                              ScriptValue::number(0.0)});
        if (fb_script_eval(base.sc_origin, arg, t, r, &ctx) && fb_script_to_vec(r, v, 2)) {
            out.lx = v[0];
            out.ly = v[1];
        }
    }
    if (base.sc_scale.has()) {
        ScriptValue arg = ScriptValue::array({ScriptValue::number(base.sx), ScriptValue::number(base.sy),
                                              ScriptValue::number(1.0)});
        if (fb_script_eval(base.sc_scale, arg, t, r, &ctx) && fb_script_to_vec(r, v, 2)) {
            out.sx = v[0];
            out.sy = v[1];
        }
    }
    if (base.sc_angles.has()) {
        ScriptValue arg = ScriptValue::array({ScriptValue::number(0.0), ScriptValue::number(0.0),
                                              ScriptValue::number(base.angle)});
        if (fb_script_eval(base.sc_angles, arg, t, r, &ctx)) {
            double a = 0.0;
            if (r.type == ScriptValue::Arr) {
                if (!r.arr.empty()) {
                    if (r.arr.size() >= 3) {
                        if (fb_script_to_num(r.arr[2], a)) out.angle = a;
                    } else if (fb_script_to_num(r.arr.back(), a)) {
                        out.angle = a;
                    }
                }
            } else if (fb_script_to_num(r, a)) {
                out.angle = a;
            }
        }
    }
    if (base.sc_color.has()) {
        ScriptValue arg = ScriptValue::array({ScriptValue::number(base.cr), ScriptValue::number(base.cg),
                                              ScriptValue::number(base.cb)});
        if (fb_script_eval(base.sc_color, arg, t, r, &ctx) && fb_script_to_vec(r, v, 3)) {
            out.cr = v[0];
            out.cg = v[1];
            out.cb = v[2];
        }
    }
    if (base.sc_alpha.has()) {
        double a = 0.0;
        if (fb_script_eval(base.sc_alpha, ScriptValue::number(base.alpha), t, r, &ctx) && fb_script_to_num(r, a))
            out.alpha = a;
    }
    if (base.sc_brightness.has()) {
        double b = 0.0;
        if (fb_script_eval(base.sc_brightness, ScriptValue::number(base.brightness), t, r, &ctx) &&
            fb_script_to_num(r, b))
            out.brightness = b;
    }
    if (base.sc_visible.has()) {
        bool vis = true;
        if (fb_script_eval(base.sc_visible, ScriptValue::boolean(base.visible_default), t, r, &ctx) &&
            fb_script_truthy(r, vis)) {
            if (!vis) out.skip = true;
        }
    }
    /* M3.3i: apply engine.animate tweens for this layer after the bound property scripts. */
    if (layer_index >= 0 && (size_t)layer_index < sc.layer_tweens.size()) {
        auto &tweens = sc.layer_tweens[(size_t)layer_index];
        for (LayerTween &tw : tweens) {
            if (tw.stopped) {
                if (!tw.cancel_fired) {
                    tw.cancel_fired = true;
                    if (tw.on_cancel.type == ScriptValue::Func && tw.on_cancel.fn) {
                        std::map<std::string, ScriptValue> clp, csp;
                        const int cli = (size_t)layer_index < sc.layers.size() ? layer_index : -1;
                        ScriptCtx cctx = fb_make_script_ctx(sc, cli >= 0 ? sc.layers[(size_t)cli] : base, t, clp, csp,
                                                            nullptr, cli);
                        ScriptValue cret;
                        std::string cerr;
                        if (!fb_js_invoke(*tw.on_cancel.fn, {}, &cctx, t, tw.owner_rt,
                                          tw.owner_rt ? &tw.owner_rt->globals : nullptr, cret, cerr)) {
                            if (std::getenv("FB_SCRIPT_DEBUG"))
                                std::fprintf(stderr, "animate onCancelled error: %s\n", cerr.c_str());
                        }
                    }
                }
                continue;
            }
            const double t0 = tw.start_time + tw.delay;
            double p = 1.0;
            if (t < t0) p = 0.0;
            else if (tw.duration > 1e-9) p = std::clamp((t - t0) / tw.duration, 0.0, 1.0);
            double e = p;
            if (tw.easing == 1) e = p * p;
            else if (tw.easing == 2) e = 1.0 - (1.0 - p) * (1.0 - p);
            else if (tw.easing == 3) e = p < 0.5 ? 2.0 * p * p : 1.0 - 2.0 * (1.0 - p) * (1.0 - p);
            double vals[4] = {0, 0, 0, 0};
            for (int k = 0; k < tw.comps && k < 4; k++) vals[k] = tw.start[k] + (tw.target[k] - tw.start[k]) * e;
            if (tw.prop == "alpha") out.alpha = vals[0];
            else if (tw.prop == "brightness") out.brightness = vals[0];
            else if (tw.prop == "origin") {
                out.lx = vals[0];
                out.ly = vals[1];
            } else if (tw.prop == "color") {
                out.cr = vals[0];
                out.cg = vals[1];
                out.cb = vals[2];
            } else if (tw.prop == "scale") {
                out.sx = vals[0];
                out.sy = vals[1];
            }
            if (p >= 1.0 - 1e-9 && !tw.complete_fired) {
                tw.complete_fired = true;
                if (tw.on_complete.type == ScriptValue::Func && tw.on_complete.fn) {
                    std::map<std::string, ScriptValue> clp, csp;
                    const int cli = (size_t)layer_index < sc.layers.size() ? layer_index : -1;
                    ScriptCtx cctx = fb_make_script_ctx(sc, cli >= 0 ? sc.layers[(size_t)cli] : base, t, clp, csp,
                                                        nullptr, cli);
                    ScriptValue cret;
                    std::string cerr;
                    if (!fb_js_invoke(*tw.on_complete.fn, {}, &cctx, t, tw.owner_rt,
                                      tw.owner_rt ? &tw.owner_rt->globals : nullptr, cret, cerr)) {
                        if (std::getenv("FB_SCRIPT_DEBUG"))
                            std::fprintf(stderr, "animate onComplete error: %s\n", cerr.c_str());
                    }
                }
            }
        }
    }
}

/* ---- M3.3d cursor events (cursorDown / cursorUp / cursorClick) ---- */

/* All scripts bound to a layer's dynamic properties (any of them may export cursor events). */
static bool fb_layer_has_cursor(const Layer &L) {
    const PropScript *slots[] = {&L.sc_origin,  &L.sc_scale, &L.sc_angles, &L.sc_color,
                                 &L.sc_alpha,   &L.sc_brightness, &L.sc_visible};
    for (const PropScript *ps : slots) {
        if (!ps->prog) continue;
        if (!ps->prog->cursor_down.body.empty() || !ps->prog->cursor_up.body.empty() ||
            !ps->prog->cursor_click.body.empty() || !ps->prog->cursor_enter.body.empty() ||
            !ps->prog->cursor_leave.body.empty() || !ps->prog->cursor_move.body.empty())
            return true;
    }
    return false;
}

/* Inverse-transforms a world point into a layer's local box (localPosition from top-left). */
static bool fb_layer_hit(const Layer &L, double wx, double wy, double &lx, double &ly) {
    if (L.skip || L.w <= 0.0 || L.h <= 0.0) return false;
    const double det = L.world.a * L.world.d - L.world.b * L.world.c;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) return false;
    const double dx = wx - L.world.tx, dy = wy - L.world.ty;
    const double px = (L.world.d * dx - L.world.b * dy) / det;
    const double py = (-L.world.c * dx + L.world.a * dy) / det;
    if (std::fabs(px) > L.w * 0.5 || std::fabs(py) > L.h * 0.5) return false;
    lx = px + L.w * 0.5;
    ly = L.h * 0.5 - py;
    return true;
}

static void fb_layer_local(const Layer &L, double wx, double wy, double &lx, double &ly) {
    const double det = L.world.a * L.world.d - L.world.b * L.world.c;
    if (!std::isfinite(det) || std::fabs(det) < 1e-12) {
        lx = ly = 0.0;
        return;
    }
    const double dx = wx - L.world.tx, dy = wy - L.world.ty;
    lx = (L.world.d * dx - L.world.b * dy) / det + L.w * 0.5;
    ly = L.h * 0.5 - (-L.world.c * dx + L.world.a * dy) / det;
}

/* Topmost scripted solid/image layer under a world point (-1 = none); optional local coords. */
static int fb_cursor_hit_layer(const FbScene &sc, double wx, double wy, double *lx, double *ly) {
    for (int i = (int)sc.eval_layers.size() - 1; i >= 0; i--) {
        const Layer &L = sc.eval_layers[(size_t)i];
        if (L.kind != LayerKind::Solid && L.kind != LayerKind::Image) continue;
        double ax = 0.0, ay = 0.0;
        if (!fb_layer_hit(L, wx, wy, ax, ay)) continue;
        if (!fb_layer_has_cursor(L)) continue;
        if (lx) *lx = ax;
        if (ly) *ly = ay;
        return i;
    }
    return -1;
}

/* which: 0 cursorDown, 1 cursorUp, 2 cursorClick, 3 cursorEnter, 4 cursorLeave, 5 cursorMove.
 * Runs every matching script on the layer. */
static void fb_fire_layer_cursor(FbScene &sc, int idx, int which, double lx, double ly) {
    if (idx < 0 || (size_t)idx >= sc.layers.size() || (size_t)idx >= sc.eval_layers.size()) return;
    Layer &base = sc.layers[(size_t)idx];
    PropScript *slots[] = {&base.sc_origin, &base.sc_scale, &base.sc_angles, &base.sc_color,
                           &base.sc_alpha,  &base.sc_brightness, &base.sc_visible};
    sc.ev_wx = sc.input_world_x;
    sc.ev_wy = sc.input_world_y;
    sc.ev_lx = lx;
    sc.ev_ly = ly;
    for (PropScript *ps : slots) {
        if (!ps->prog || !ps->rt) continue;
        const ScriptFn *fn;
        switch (which) {
        case 0: fn = &ps->prog->cursor_down; break;
        case 1: fn = &ps->prog->cursor_up; break;
        case 2: fn = &ps->prog->cursor_click; break;
        case 3: fn = &ps->prog->cursor_enter; break;
        case 4: fn = &ps->prog->cursor_leave; break;
        default: fn = &ps->prog->cursor_move; break;
        }
        if (fn->body.empty()) continue;
        std::map<std::string, ScriptValue> lp, sp;
        ScriptCtx ctx = fb_make_script_ctx(sc, base, sc.anim_time, lp, sp, nullptr, idx);
        if (!fb_script_pump(*ps, sc.anim_time, &ctx)) continue;
        std::map<std::string, ScriptValue> seed;
        seed[fn->params.empty() ? std::string("event") : fn->params[0]] = ScriptValue::builtin("cursorEvent");
        ScriptValue ret;
        if (!fb_js_run_body(*ps, fn->body, sc.anim_time, &ctx, std::move(seed), false, false, ret)) {
            if (std::getenv("FB_SCRIPT_DEBUG")) std::fprintf(stderr, "cursor event handler failed\n");
        }
    }
    sc.ev_wx = sc.ev_wy = sc.ev_lx = sc.ev_ly = 0.0;
}

/* Hover tracking (no active drag): topmost scripted layer under the cursor gets cursorEnter on
 * entering, cursorMove on every cursor position change while over it and cursorLeave when the
 * hovered layer changes or the cursor leaves all scripted layers. */
static void fb_cursor_hover_update(FbScene &sc, double wx, double wy, bool moved) {
    double lx = 0.0, ly = 0.0;
    const int hit = fb_cursor_hit_layer(sc, wx, wy, &lx, &ly);
    if (hit != sc.cursor_hover_layer) {
        const int old = sc.cursor_hover_layer;
        sc.cursor_hover_layer = hit;
        if (old >= 0 && (size_t)old < sc.eval_layers.size()) {
            double olx = 0.0, oly = 0.0;
            fb_layer_local(sc.eval_layers[(size_t)old], wx, wy, olx, oly);
            fb_fire_layer_cursor(sc, old, 4, olx, oly);
        }
        if (hit >= 0) {
            fb_fire_layer_cursor(sc, hit, 3, lx, ly);
            if (moved) fb_fire_layer_cursor(sc, hit, 5, lx, ly);
        }
    } else if (hit >= 0 && moved) {
        fb_fire_layer_cursor(sc, hit, 5, lx, ly);
    }
}

/* Detects left-button transitions and cursor movement between compose/draw calls and dispatches
 * cursor events: cursorDown on the topmost scripted layer under the cursor, cursorUp on the
 * press-captured layer on release, cursorClick only when released over that same layer, plus
 * cursorEnter/cursorLeave/cursorMove hover tracking. While a capture is active (button held
 * after pressing a scripted layer) only that layer receives cursorMove, even outside its box;
 * no enter/leave/other-layer events are sent until the button is released. */
static void fb_cursor_events(FbScene &sc, double now) {
    (void)now;
    if (!sc.has_cursor_events) {
        sc.prev_left_down = sc.input_left_down;
        sc.cursor_press_layer = -1;
        sc.cursor_hover_layer = -1;
        sc.cursor_have_prev = false;
        return;
    }
    const bool down = sc.input_left_down;
    const bool pressed = down && !sc.prev_left_down;
    const bool released = !down && sc.prev_left_down;
    const double wx = sc.input_world_x, wy = sc.input_world_y;
    const bool moved = !sc.cursor_have_prev || std::fabs(wx - sc.cursor_prev_wx) > 1e-9 ||
                       std::fabs(wy - sc.cursor_prev_wy) > 1e-9;
    if (pressed) {
        double lx = 0.0, ly = 0.0;
        const int hit = fb_cursor_hit_layer(sc, wx, wy, &lx, &ly);
        sc.cursor_press_layer = hit;
        if (hit >= 0) {
            if (sc.cursor_hover_layer != hit) {
                if (sc.cursor_hover_layer >= 0 && (size_t)sc.cursor_hover_layer < sc.eval_layers.size()) {
                    double olx = 0.0, oly = 0.0;
                    fb_layer_local(sc.eval_layers[(size_t)sc.cursor_hover_layer], wx, wy, olx, oly);
                    fb_fire_layer_cursor(sc, sc.cursor_hover_layer, 4, olx, oly);
                }
                sc.cursor_hover_layer = hit;
                fb_fire_layer_cursor(sc, hit, 3, lx, ly);
            }
            fb_fire_layer_cursor(sc, hit, 0, lx, ly);
        } else {
            fb_cursor_hover_update(sc, wx, wy, moved);
        }
    } else if (down) {
        if (sc.cursor_press_layer >= 0) {
            /* drag capture: only the pressed layer gets cursorMove, even outside its bounds. */
            if (moved && (size_t)sc.cursor_press_layer < sc.eval_layers.size()) {
                double lx = 0.0, ly = 0.0;
                fb_layer_local(sc.eval_layers[(size_t)sc.cursor_press_layer], wx, wy, lx, ly);
                fb_fire_layer_cursor(sc, sc.cursor_press_layer, 5, lx, ly);
            }
        } else {
            fb_cursor_hover_update(sc, wx, wy, moved);
        }
    } else {
        if (released) {
            const int pi = sc.cursor_press_layer;
            sc.cursor_press_layer = -1;
            if (pi >= 0 && (size_t)pi < sc.eval_layers.size() && (size_t)pi < sc.layers.size()) {
                double lx = 0.0, ly = 0.0;
                fb_layer_local(sc.eval_layers[(size_t)pi], wx, wy, lx, ly);
                fb_fire_layer_cursor(sc, pi, 1, lx, ly);
                double hx = 0.0, hy = 0.0;
                if (fb_layer_hit(sc.eval_layers[(size_t)pi], wx, wy, hx, hy))
                    fb_fire_layer_cursor(sc, pi, 2, hx, hy);
            }
        }
        fb_cursor_hover_update(sc, wx, wy, moved);
    }
    sc.prev_left_down = down;
    sc.cursor_prev_wx = wx;
    sc.cursor_prev_wy = wy;
    sc.cursor_have_prev = true;
}

/* M3.4d: advances an MP4 video texture to the frame matching scene time `time_s` (seconds).
 * Frames are prefetched sequentially; when the stream reaches EOF the loop duration is known
 * (last pts + 1/fps) and later times wrap with fmod and restart the decoder. */
static bool fb_video_tex_update(Texture &tex, double time_s) {
    if (!tex.is_video) return true;
    if (tex.video_failed || !tex.video || !tex.video_opened || tex.w <= 0 || tex.h <= 0) return false;
    double target = std::isfinite(time_s) ? time_s * 1000.0 : 0.0;
    if (target < 0.0) target = 0.0;
    if (tex.video_duration > 0.0) target = std::fmod(target, tex.video_duration);
    if (tex.video_have_frame && target + 1e-6 < tex.video_cur_pts) {
        fb_video_restart(tex.video);
        tex.video_have_next = false;
        tex.video_eof = false;
        tex.video_have_frame = false;
        tex.video_cur_pts = 0.0;
    }
    if (!tex.video_have_next && !tex.video_eof) {
        double pts = 0.0;
        int r = fb_video_next_pts_ms(tex.video, &pts);
        if (r == 0) {
            tex.video_have_next = true;
            tex.video_next_pts = pts;
        } else if (r == 1) {
            tex.video_eof = true;
        } else {
            tex.video_failed = true;
            return false;
        }
    }
    int guard = 0;
    while (tex.video_have_next && tex.video_next_pts <= target + 1e-6 && guard++ < 2000) {
        const size_t n = (size_t)tex.w * (size_t)tex.h;
        if (tex.video_bgra.size() != n * 4) tex.video_bgra.assign(n * 4, 0);
        int r = fb_video_read_frame(tex.video, tex.video_bgra.data());
        if (r != 0) {
            tex.video_failed = true;
            return false;
        }
        tex.video_cur_pts = tex.video_next_pts;
        tex.video_have_frame = true;
        if (tex.rgba.size() != n * 4) tex.rgba.assign(n * 4, 0);
        const uint8_t *s = tex.video_bgra.data();
        uint8_t *d = tex.rgba.data();
        for (size_t i = 0; i < n; i++) {
            d[i * 4 + 0] = s[i * 4 + 2];
            d[i * 4 + 1] = s[i * 4 + 1];
            d[i * 4 + 2] = s[i * 4 + 0];
            d[i * 4 + 3] = 255;
        }
        tex.video_frame_id++;
        double pts = 0.0;
        int nr = fb_video_next_pts_ms(tex.video, &pts);
        if (nr == 0) {
            tex.video_have_next = true;
            tex.video_next_pts = pts;
        } else if (nr == 1) {
            tex.video_have_next = false;
            tex.video_eof = true;
            const double fps = tex.video_fps > 0.0 ? tex.video_fps : 10.0;
            tex.video_duration = tex.video_cur_pts + 1000.0 / fps;
            if (tex.video_duration > 0.0 && target >= tex.video_duration - 1e-6) {
                target = std::fmod(target, tex.video_duration);
                fb_video_restart(tex.video);
                tex.video_eof = false;
                tex.video_have_frame = false;
                tex.video_have_next = false;
                double rpts = 0.0;
                if (fb_video_next_pts_ms(tex.video, &rpts) == 0) {
                    tex.video_have_next = true;
                    tex.video_next_pts = rpts;
                }
            }
        } else {
            tex.video_failed = true;
            return false;
        }
    }
    return tex.video_have_frame;
}

static std::shared_ptr<Texture> fb_load_texture(TexCache &cache, const std::string &raw,
                                                const std::string &material_path, std::string &err) {
    std::vector<std::string> cands;
    auto addc = [&](const std::string &s) {
        std::string n;
        if (fb_normalize_rel(s, n) && std::find(cands.begin(), cands.end(), n) == cands.end()) cands.push_back(n);
    };
    addc(raw);
    addc(raw + ".tex");
    size_t ms = material_path.find_last_of('/');
    if (ms != std::string::npos) addc(material_path.substr(0, ms + 1) + raw);
    std::string base = raw;
    size_t s2 = base.find_last_of("/\\");
    if (s2 != std::string::npos) base = base.substr(s2 + 1);
    addc("materials/" + base);
    addc("materials/" + base + ".tex");
    for (const auto &c : cands) {
        auto it = cache.ok.find(c);
        if (it != cache.ok.end()) return it->second;
        auto bit = cache.bad.find(c);
        if (bit != cache.bad.end()) {
            err = bit->second;
            continue;
        }
        /* M3.4d: MP4 video texture (loose project files only; decoded by Media Foundation). */
        if (c.size() >= 4 && c.compare(c.size() - 4, 4, ".mp4") == 0) {
            if (!cache.vfs || cache.vfs->from_pkg) {
                cache.bad[c] = "video texture '" + c + "' requires loose project files";
                err = cache.bad[c];
                continue;
            }
            const std::string full = fb_join_path(cache.vfs->root, c);
            if (!fb_path_is_file(fb_u8path(full))) continue;
            Texture t;
            t.is_video = true;
            t.video_path = full;
            if (fb_video_open(&t.video, full.c_str(), 0) != 0 || !t.video) {
                cache.bad[c] = "video texture '" + c + "' failed to open";
                err = cache.bad[c];
                continue;
            }
            t.w = fb_video_width(t.video);
            t.h = fb_video_height(t.video);
            t.video_fps = fb_video_fps(t.video);
            if (t.w <= 0 || t.h <= 0 || t.w > (int)kMaxDimension || t.h > (int)kMaxDimension) {
                fb_video_close(t.video);
                t.video = nullptr;
                cache.bad[c] = "video texture '" + c + "' has invalid dimensions";
                err = cache.bad[c];
                continue;
            }
            t.rgba.assign((size_t)t.w * (size_t)t.h * 4, 0);
            t.video_bgra.assign((size_t)t.w * (size_t)t.h * 4, 0);
            double pts = 0.0;
            if (fb_video_next_pts_ms(t.video, &pts) == 0) {
                t.video_have_next = true;
                t.video_next_pts = pts;
            } else {
                t.video_eof = true;
            }
            t.video_opened = true;
            auto sp = std::make_shared<Texture>(std::move(t));
            cache.ok[c] = sp;
            return sp;
        }
        std::vector<uint8_t> bytes;
        std::string rerr;
        if (!fb_vfs_read(*cache.vfs, c, bytes, rerr)) continue;
        Texture t;
        std::string derr;
        if (!fb_decode_tex(bytes.data(), bytes.size(), t, derr)) {
            cache.bad[c] = "texture '" + c + "': " + derr;
            err = cache.bad[c];
            continue;
        }
        auto sp = std::make_shared<Texture>(std::move(t));
        cache.ok[c] = sp;
        return sp;
    }
    if (err.empty()) err = "missing texture '" + raw + "'";
    return nullptr;
}

static void fb_parse_color(const Json *v, double color[3]) {
    double c[3] = {1, 1, 1};
    double t[3] = {0, 0, 0};
    if (v) {
        int n = fb_json_vec(v, t, 3);
        if (n > 0) {
            for (int k = 0; k < 3 && k < n; k++) c[k] = t[k];
        }
    }
    for (int k = 0; k < 3; k++) color[k] = c[k];
}

/* M3.5a/b: loads a clean-room 3D model descriptor (JSON) and its OBJ mesh(es).
 * Model JSON is either one part object or an array of part objects (multi-part models):
 *   { "mesh": "models/x.obj", "texture": "textures/x.tex" | "material": "materials/x.json",
 *     "color": "1 1 1", "light": "0.4 0.7 -0.6", "ambient": 0.25,
 *     "origin": [x,y,z], "scale": [sx,sy,sz], "angles": [ax,ay,az] }
 * A material JSON contributes its first pass texture (passes[0].textures[0]).
 * OBJ subset: `v x y z`, `vt u v`, `vn x y z`, `f` polygons (fanned to triangles) with
 * `v`, `v/vt`, `v//vn`, `v/vt/vn` refs (negative indices supported). Triangles whose three
 * vertices all have vn use per-vertex (smooth) normals; otherwise flat face normals. */
static bool fb_m3_load_obj(const Vfs &vfs, const std::string &mesh_rel, const std::string &dir,
                           std::vector<Model3D::Tri> &out, std::string &opath, std::string &err) {
    std::vector<std::string> cands;
    auto addc = [&](const std::string &s) {
        if (!s.empty() && std::find(cands.begin(), cands.end(), s) == cands.end()) cands.push_back(s);
    };
    addc(mesh_rel);
    if (!dir.empty()) addc(dir + mesh_rel);
    addc("models/" + mesh_rel);
    std::vector<uint8_t> obytes;
    for (const auto &c : cands) {
        std::string oe;
        if (fb_vfs_read(vfs, c, obytes, oe)) {
            opath = c;
            break;
        }
    }
    if (opath.empty()) {
        err = "mesh '" + mesh_rel + "' not found";
        return false;
    }
    std::vector<std::array<double, 3>> pos, nrm;
    std::vector<std::array<double, 2>> uvs;
    const std::string osrc(obytes.begin(), obytes.end());
    auto tokens = [](const std::string &ln) {
        std::vector<std::string> out;
        size_t p = 0;
        while (p < ln.size()) {
            while (p < ln.size() && (ln[p] == ' ' || ln[p] == '\t' || ln[p] == '\r')) p++;
            const size_t s = p;
            while (p < ln.size() && ln[p] != ' ' && ln[p] != '\t' && ln[p] != '\r') p++;
            if (p > s) out.push_back(ln.substr(s, p - s));
        }
        return out;
    };
    auto obj_idx = [](const std::string &x, int count) -> int {
        if (x.empty()) return -1;
        int v = std::atoi(x.c_str());
        if (v < 0) v = count + v;
        else v -= 1;
        return v;
    };
    size_t i = 0;
    const size_t n = osrc.size();
    while (i < n) {
        size_t e = osrc.find('\n', i);
        if (e == std::string::npos) e = n;
        std::string line = osrc.substr(i, e - i);
        i = e + 1;
        const size_t a = line.find_first_not_of(" \t\r");
        if (a == std::string::npos || line[a] == '#') continue;
        const std::vector<std::string> tk = tokens(line.substr(a));
        if (tk.empty()) continue;
        if (tk[0] == "v" && tk.size() >= 4) {
            pos.push_back({std::atof(tk[1].c_str()), std::atof(tk[2].c_str()), std::atof(tk[3].c_str())});
        } else if (tk[0] == "vt" && tk.size() >= 3) {
            uvs.push_back({std::atof(tk[1].c_str()), std::atof(tk[2].c_str())});
        } else if (tk[0] == "vn" && tk.size() >= 4) {
            nrm.push_back({std::atof(tk[1].c_str()), std::atof(tk[2].c_str()), std::atof(tk[3].c_str())});
        } else if (tk[0] == "f" && tk.size() >= 4) {
            struct Ref {
                int p = -1, t = -1, n = -1;
            };
            std::vector<Ref> refs;
            for (size_t k = 1; k < tk.size(); k++) {
                const std::string &s = tk[k];
                Ref r;
                const size_t s1 = s.find('/');
                if (s1 == std::string::npos) {
                    r.p = obj_idx(s, (int)pos.size());
                } else {
                    r.p = obj_idx(s.substr(0, s1), (int)pos.size());
                    const size_t s2 = s.find('/', s1 + 1);
                    const std::string ts = s2 == std::string::npos ? s.substr(s1 + 1) : s.substr(s1 + 1, s2 - s1 - 1);
                    if (!ts.empty()) r.t = obj_idx(ts, (int)uvs.size());
                    if (s2 != std::string::npos) {
                        const std::string ns = s.substr(s2 + 1);
                        if (!ns.empty()) r.n = obj_idx(ns, (int)nrm.size());
                    }
                }
                if (r.p >= 0 && r.p < (int)pos.size()) refs.push_back(r);
            }
            for (size_t k = 2; k < refs.size(); k++) {
                const size_t tri[3] = {0, k - 1, k};
                Model3D::Tri t;
                bool all_n = true;
                for (int c = 0; c < 3; c++) {
                    const Ref &r = refs[tri[c]];
                    for (int d = 0; d < 3; d++) t.pos[c][d] = pos[(size_t)r.p][d];
                    if (r.t >= 0 && r.t < (int)uvs.size()) {
                        t.uv[c][0] = uvs[(size_t)r.t][0];
                        t.uv[c][1] = uvs[(size_t)r.t][1];
                    } else {
                        t.uv[c][0] = 0.5;
                        t.uv[c][1] = 0.5;
                    }
                    if (r.n >= 0 && r.n < (int)nrm.size()) {
                        double nn[3] = {nrm[(size_t)r.n][0], nrm[(size_t)r.n][1], nrm[(size_t)r.n][2]};
                        const double nl = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                        if (nl > 1e-12) {
                            for (int d = 0; d < 3; d++) t.nrm[c][d] = nn[d] / nl;
                        } else {
                            all_n = false;
                            for (int d = 0; d < 3; d++) t.nrm[c][d] = 0.0;
                        }
                    } else {
                        all_n = false;
                        for (int d = 0; d < 3; d++) t.nrm[c][d] = 0.0;
                    }
                }
                t.has_n = all_n;
                out.push_back(t);
            }
        }
    }
    if (out.empty()) {
        err = "mesh '" + opath + "' has no faces";
        return false;
    }
    return true;
}

static bool fb_load_model3d(const Vfs &vfs, const std::vector<uint8_t> &bytes, const std::string &mpath,
                            TexCache &cache, std::shared_ptr<Model3D> &out, std::string &err) {
    Json j;
    std::string jerr;
    if (!fb_parse_json(bytes.data(), bytes.size(), j, jerr)) {
        err = "model JSON invalid (" + jerr + ")";
        return false;
    }
    const Json *part_list = nullptr;
    if (j.type == Json::Arr) {
        part_list = &j;
    } else if (j.type == Json::Obj) {
        if (const Json *ps = j.get("parts"); ps && ps->type == Json::Arr) part_list = ps;
    } else {
        err = "model JSON must be an object or array";
        return false;
    }
    std::string dir;
    const size_t sl = mpath.find_last_of('/');
    if (sl != std::string::npos) dir = mpath.substr(0, sl + 1);
    auto m3 = std::make_shared<Model3D>();
    auto parse_part = [&](const Json &pj, Model3D::Part &part, std::string &perr) -> bool {
        if (pj.type != Json::Obj) {
            perr = "model part is not an object";
            return false;
        }
        std::string mesh_rel;
        if (!pj.get("mesh") || !fb_json_str(pj.get("mesh"), mesh_rel) || mesh_rel.empty()) {
            perr = "model part has no mesh";
            return false;
        }
        /* texture: explicit "texture", or first pass texture of a "material" JSON. */
        std::string tex_rel;
        if (pj.get("texture")) fb_json_str(pj.get("texture"), tex_rel);
        std::string mat_path;
        if (tex_rel.empty() && pj.get("material") && fb_json_str(pj.get("material"), mat_path) && !mat_path.empty()) {
            std::vector<uint8_t> mb;
            std::string mrerr;
            std::string mt = mat_path;
            if (!fb_vfs_read(vfs, mt, mb, mrerr)) {
                std::string m2 = mat_path + ".json";
                if (fb_vfs_read(vfs, m2, mb, mrerr))
                    mt = m2;
                else {
                    perr = "material '" + mat_path + "' not found";
                    return false;
                }
            }
            Json mj;
            std::string mjerr;
            if (!fb_parse_json(mb.data(), mb.size(), mj, mjerr) || mj.type != Json::Obj) {
                perr = "material '" + mt + "' is not valid JSON";
                return false;
            }
            const Json *passes = mj.get("passes");
            if (passes && passes->type == Json::Arr && !passes->a.empty() && passes->a[0].type == Json::Obj) {
                const Json *textures = passes->a[0].get("textures");
                if (textures && textures->type == Json::Arr && !textures->a.empty()) {
                    const Json *t0 = fb_dyn_value(&textures->a[0]);
                    if (t0 && t0->type == Json::Str) tex_rel = t0->s;
                }
            }
            if (tex_rel.empty()) {
                perr = "material '" + mt + "' has no texture";
                return false;
            }
            mat_path = mt;
        }
        if (!tex_rel.empty()) {
            std::string terr;
            part.tex = fb_load_texture(cache, tex_rel, mat_path.empty() ? mpath : mat_path, terr);
            if (!part.tex || !part.tex->valid_image(0)) {
                perr = "model texture '" + tex_rel + "' missing";
                return false;
            }
        }
        if (pj.get("color")) fb_parse_color(pj.get("color"), part.color);
        if (pj.get("light")) {
            double t[3] = {part.light[0], part.light[1], part.light[2]};
            const int n = fb_json_vec(pj.get("light"), t, 3);
            if (n > 0)
                for (int k = 0; k < 3; k++) part.light[k] = t[k];
        }
        double amb = part.ambient;
        if (pj.get("ambient") && fb_json_num(pj.get("ambient"), amb)) part.ambient = std::clamp(amb, 0.0, 1.0);
        auto vec3 = [&](const char *key, double *dst) {
            if (!pj.get(key)) return;
            double t[3] = {dst[0], dst[1], dst[2]};
            const int n = fb_json_vec(pj.get(key), t, 3);
            if (n > 0)
                for (int k = 0; k < 3; k++) dst[k] = t[k];
        };
        vec3("origin", part.pos);
        vec3("scale", part.scale);
        vec3("angles", part.rot);
        std::string opath;
        if (!fb_m3_load_obj(vfs, mesh_rel, dir, part.tris, opath, perr)) return false;
        return true;
    };
    if (part_list) {
        for (const Json &pj : part_list->a) {
            Model3D::Part part;
            std::string perr;
            if (!parse_part(pj, part, perr)) {
                err = perr;
                return false;
            }
            m3->parts.push_back(std::move(part));
        }
    } else {
        Model3D::Part part;
        std::string perr;
        if (!parse_part(j, part, perr)) {
            err = perr;
            return false;
        }
        m3->parts.push_back(std::move(part));
    }
    if (m3->parts.empty()) {
        err = "model has no parts";
        return false;
    }
    out = std::move(m3);
    return true;
}

/* ---------------- M3.1b timeline parsing + evaluation ---------------- */

static bool fb_json_handle_flag(const Json *h, const char *key, bool &out) {
    if (!h || h->type != Json::Obj) return false;
    const Json *v = h->get(key);
    if (!v) return false;
    if (v->type == Json::Bool) {
        out = v->b;
        return true;
    }
    if (v->type == Json::Num) {
        out = v->n != 0.0;
        return true;
    }
    return false;
}

static double fb_json_handle_num(const Json *h, const char *key) {
    double v = 0.0;
    if (h && h->type == Json::Obj && fb_json_num(h->get(key), v) && std::isfinite(v)) return v;
    return 0.0;
}

/* Parses one property's `animation` object (channels c0..c3, options fps/length/mode/
 * wraploop/startpaused/name, relative). Keyframe handles: enabled=false -> straight chord
 * toward that neighbour; magic=true -> slope through both neighbours; hand-dragged ->
 * 5*y/(x*span). Returns true when at least one channel has keys; malformed animations are
 * reported through diag and ignored (the property keeps its base value). */
static bool fb_parse_timeline(const Json *anim, const std::string &label, const char *prop,
                              Timeline &out, Diag &diag) {
    if (!anim || anim->type != Json::Obj) return false;
    const Json *options = anim->get("options");
    if (!options || options->type != Json::Obj) {
        diag.add("%s: %s animation has no options; animation ignored", label.c_str(), prop);
        return false;
    }
    Timeline tl;
    if (options->get("fps")) {
        double v = 0.0;
        if (!fb_json_num(options->get("fps"), v) || !(v > 0.0) || v > 1000.0) {
            diag.add("%s: %s animation fps is invalid; animation ignored", label.c_str(), prop);
            return false;
        }
        tl.fps = v;
    }
    if (options->get("mode")) {
        std::string mode;
        fb_json_str(options->get("mode"), mode);
        if (mode.empty() || mode == "loop") tl.mode = Timeline::Loop;
        else if (mode == "single") tl.mode = Timeline::Single;
        else if (mode == "mirror") tl.mode = Timeline::Mirror;
        else {
            diag.add("%s: %s animation mode '%s' is unsupported; animation ignored", label.c_str(), prop,
                     mode.c_str());
            return false;
        }
    }
    if (options->get("wraploop")) fb_json_bool(options->get("wraploop"), tl.wrap);
    if (options->get("startpaused")) fb_json_bool(options->get("startpaused"), tl.paused);
    tl.wrap = tl.wrap && tl.mode == Timeline::Loop;
    if (anim->get("relative")) fb_json_bool(anim->get("relative"), tl.relative);

    struct RawKey {
        double frame, value;
        const Json *back;
        const Json *front;
    };
    std::vector<RawKey> raws[4];
    double max_frame = 0.0;
    for (int c = 0; c < 4; c++) {
        char key[4] = {'c', (char)('0' + c), 0, 0};
        const Json *arr = anim->get(key);
        if (!arr) continue;
        if (arr->type != Json::Arr) {
            diag.add("%s: %s animation %s is not an array; channel ignored", label.c_str(), prop, key);
            continue;
        }
        bool bad_key = false;
        for (const Json &kv : arr->a) {
            if (kv.type != Json::Obj) {
                bad_key = true;
                continue;
            }
            double fr = 0.0, val = 0.0;
            if (!fb_json_num(kv.get("frame"), fr) || !fb_json_num(kv.get("value"), val) || !std::isfinite(fr) ||
                !std::isfinite(val) || std::fabs(fr) > 1e6 || std::fabs(val) > 1e9) {
                bad_key = true;
                continue;
            }
            if (raws[c].size() >= 1024) {
                bad_key = true;
                break;
            }
            const Json *back = kv.get("back"), *front = kv.get("front");
            raws[c].push_back({fr, val, back && back->type == Json::Obj ? back : nullptr,
                               front && front->type == Json::Obj ? front : nullptr});
        }
        if (bad_key)
            diag.add("%s: %s animation %s has invalid or excess keyframes; bad keys skipped", label.c_str(), prop,
                     key);
        if (raws[c].empty()) continue;
        std::stable_sort(raws[c].begin(), raws[c].end(),
                         [](const RawKey &a, const RawKey &b) { return a.frame < b.frame; });
        for (const RawKey &r : raws[c]) max_frame = std::max(max_frame, r.frame);
    }
    double length = 0.0;
    if (options->get("length") && fb_json_num(options->get("length"), length) && length >= 1.0 &&
        length <= 1e6) {
        tl.length = length;
    } else {
        tl.length = std::max(1.0, max_frame);
        bool any_keys = false;
        for (int c = 0; c < 4; c++)
            if (!raws[c].empty()) any_keys = true;
        if (!any_keys) return false;
        if (options->get("length"))
            diag.add("%s: %s animation length is invalid; using %.3g frames", label.c_str(), prop, tl.length);
    }

    struct Neigh {
        double frame, value;
    };
    bool any = false;
    for (int c = 0; c < 4; c++) {
        const std::vector<RawKey> &raw = raws[c];
        const int n = (int)raw.size();
        if (n == 0) continue;
        any = true;
        out.ch[c].resize((size_t)n);
        for (int k = 0; k < n; k++) {
            const RawKey &cur = raw[(size_t)k];
            bool have_before = false, have_after = false;
            Neigh before{}, after{};
            if (k > 0) {
                before = {raw[(size_t)k - 1].frame, raw[(size_t)k - 1].value};
                have_before = true;
            } else if (tl.wrap) {
                for (int j = n - 1; j >= 0; j--) {
                    double f = raw[(size_t)j].frame - tl.length;
                    if (f < cur.frame) {
                        before = {f, raw[(size_t)j].value};
                        have_before = true;
                        break;
                    }
                }
            }
            if (k + 1 < n) {
                after = {raw[(size_t)k + 1].frame, raw[(size_t)k + 1].value};
                have_after = true;
            } else if (tl.wrap) {
                for (int j = 0; j < n; j++) {
                    double f = raw[(size_t)j].frame + tl.length;
                    if (f > cur.frame) {
                        after = {f, raw[(size_t)j].value};
                        have_after = true;
                        break;
                    }
                }
            }
            double through = 0.0;
            if (have_before && have_after && after.frame > before.frame)
                through = (after.value - before.value) / (after.frame - before.frame);
            auto side_slope = [&](const Json *h, const Neigh &nb, bool have_nb) -> double {
                bool enabled = true, magic = false;
                bool have_enabled = fb_json_handle_flag(h, "enabled", enabled);
                fb_json_handle_flag(h, "magic", magic);
                if (have_enabled && !enabled) {
                    if (have_nb && nb.frame != cur.frame) return (nb.value - cur.value) / (nb.frame - cur.frame);
                    return 0.0;
                }
                if (magic) return through;
                double x = fb_json_handle_num(h, "x"), y = fb_json_handle_num(h, "y");
                double span = have_nb ? std::fabs(nb.frame - cur.frame) : 0.0;
                if (std::fabs(x) < 1e-6 || span < 1e-6) return 0.0;
                return std::clamp(5.0 * y / (x * span), -1e6, 1e6);
            };
            AnimKey key;
            key.frame = cur.frame;
            key.value = cur.value;
            key.slope_in = side_slope(cur.back, before, have_before);
            key.slope_out = side_slope(cur.front, after, have_after);
            out.ch[c][(size_t)k] = key;
        }
    }
    if (!any) return false;
    out.fps = tl.fps;
    out.length = tl.length;
    out.mode = tl.mode;
    out.wrap = tl.wrap;
    out.paused = tl.paused;
    out.relative = tl.relative;
    return true;
}

static const Json *fb_prop_animation(const Json *prop) {
    if (!prop || prop->type != Json::Obj) return nullptr;
    const Json *a = prop->get("animation");
    return (a && a->type == Json::Obj) ? a : nullptr;
}

/* Frame shown at scene time `time_s` seconds for loop / single / mirror modes. */
static double fb_tl_frame_at(const Timeline &tl, double time_s) {
    if (tl.paused || !(time_s > 0.0)) return 0.0;
    const double L = tl.length;
    if (!(L > 0.0)) return 0.0;
    double pos = time_s * tl.fps;
    if (tl.mode == Timeline::Single) return std::clamp(pos, 0.0, L);
    if (tl.mode == Timeline::Mirror) {
        double m = std::fmod(pos, 2.0 * L);
        if (m < 0.0) m += 2.0 * L;
        return m <= L ? m : 2.0 * L - m;
    }
    double m = std::fmod(pos, L);
    if (m < 0.0) m += L;
    return m;
}

static double fb_tl_hermite(const AnimKey &a, const AnimKey &b, double frame) {
    double span = b.frame - a.frame;
    if (!(span > 0.0)) return b.value;
    double t = (frame - a.frame) / span;
    double t2 = t * t, t3 = t2 * t;
    return (2.0 * t3 - 3.0 * t2 + 1.0) * a.value + (t3 - 2.0 * t2 + t) * span * a.slope_out +
           (3.0 * t2 - 2.0 * t3) * b.value + (t3 - t2) * span * b.slope_in;
}

/* Cubic Hermite sample of one channel at `frame`; clamps outside the key range unless a
 * wrapping loop bridges last -> first+length (and last-length -> first). */
static bool fb_tl_sample_channel(const Timeline &tl, const std::vector<AnimKey> &keys, double frame,
                                 double &out) {
    if (keys.empty()) return false;
    const AnimKey &first = keys.front(), &last = keys.back();
    bool wraps = tl.wrap && tl.mode == Timeline::Loop && tl.length > 0.0;
    if (frame >= last.frame) {
        if (wraps) {
            AnimKey b = first;
            b.frame += tl.length;
            if (b.frame > last.frame) {
                out = fb_tl_hermite(last, b, frame);
                return true;
            }
        }
        out = last.value;
        return true;
    }
    if (frame < first.frame) {
        if (wraps) {
            AnimKey a = last;
            a.frame -= tl.length;
            if (first.frame > a.frame) {
                out = fb_tl_hermite(a, first, frame);
                return true;
            }
        }
        out = first.value;
        return true;
    }
    size_t lo = 0, hi = keys.size() - 1;
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (keys[mid].frame <= frame) lo = mid;
        else hi = mid;
    }
    if (keys[lo].frame == keys[hi].frame) {
        out = keys[hi].value;
        return true;
    }
    out = fb_tl_hermite(keys[lo], keys[hi], frame);
    return true;
}

/* Evaluates channels 0..n-1 from `base` into `out` at scene time `time_s`; channels without
 * keys keep the base value, `relative` adds to base. Returns true when any channel moved. */
static bool fb_tl_eval(const Timeline &tl, const double *base, double *out, int n, double time_s) {
    if (n > 4) n = 4;
    for (int i = 0; i < n; i++) out[i] = base[i];
    double frame = fb_tl_frame_at(tl, time_s);
    bool any = false;
    for (int i = 0; i < n; i++) {
        double v = 0.0;
        if (!fb_tl_sample_channel(tl, tl.ch[i], frame, v) || !std::isfinite(v)) continue;
        out[i] = tl.relative ? base[i] + v : v;
        any = true;
    }
    return any;
}

/* Sprite-sheet frame shown at `time_s`: each TEXS frame stays for its own seconds, the
 * sequence loops (frames with zero duration are skipped). -1 for a still texture. */
static int fb_sprite_frame_at(const Texture &tex, double time_s) {
    if (tex.frames.empty()) return -1;
    double total = 0.0;
    for (const TexFrame &f : tex.frames) total += std::round(f.seconds * 1e6) / 1e6;
    if (!(total > 0.0) || !std::isfinite(time_s)) return 0;
    double into = std::fmod(time_s, total);
    if (into < 0.0) into += total;
    double end = 0.0;
    int pick = 0;
    for (int i = 0; i < (int)tex.frames.size(); i++) {
        end += std::round(tex.frames[i].seconds * 1e6) / 1e6;
        pick = i;
        if (end > into) break;
    }
    return pick;
}

static int fb_effect_kind_token(const std::string &text) {
    std::string l;
    l.reserve(text.size());
    for (char ch : text) l.push_back((char)std::tolower((unsigned char)ch));
    if (l.find("tint") != std::string::npos) return (int)EffectKind::Tint;
    if (l.find("opacity") != std::string::npos) return (int)EffectKind::Opacity;
    if (l.find("brightness") != std::string::npos) return (int)EffectKind::Brightness;
    if (l.find("scroll") != std::string::npos) return (int)EffectKind::Scroll;
    if (l.find("directional") != std::string::npos && l.find("blur") != std::string::npos)
        return (int)EffectKind::DirectionalBlur;
    if (l.find("blur") != std::string::npos) return (int)EffectKind::Blur;
    if (l.find("colorize") != std::string::npos) return (int)EffectKind::Colorize;
    if (l.find("saturation") != std::string::npos) return (int)EffectKind::Saturation;
    if (l.find("contrast") != std::string::npos) return (int)EffectKind::Contrast;
    if (l.find("hue") != std::string::npos) return (int)EffectKind::Hue;
    if (l.find("invert") != std::string::npos) return (int)EffectKind::Invert;
    if (l.find("vibrance") != std::string::npos) return (int)EffectKind::Vibrance;
    if (l.find("levels") != std::string::npos) return (int)EffectKind::Levels;
    if (l.find("sepia") != std::string::npos) return (int)EffectKind::Sepia;
    if (l.find("temperature") != std::string::npos) return (int)EffectKind::Temperature;
    if (l.find("posterize") != std::string::npos) return (int)EffectKind::Posterize;
    if (l.find("threshold") != std::string::npos) return (int)EffectKind::Threshold;
    if (l.find("glow") != std::string::npos) return (int)EffectKind::Glow;
    if (l.find("bloom") != std::string::npos) return (int)EffectKind::Bloom;
    if (l.find("pixelate") != std::string::npos) return (int)EffectKind::Pixelate;
    if (l.find("chromatic") != std::string::npos || l.find("aberration") != std::string::npos)
        return (int)EffectKind::ChromaticAberration;
    return -1;
}

/* Reads a numeric constant from the last pass that defines it (instance passes first, then
 * the project-local effect definition's passes, then material defaults if present). */
static const Json *fb_passes_const_raw(const Json *passes, const char *key) {
    if (!passes || passes->type != Json::Arr) return nullptr;
    for (int pi = (int)passes->a.size() - 1; pi >= 0; pi--) {
        const Json &p = passes->a[(size_t)pi];
        if (p.type != Json::Obj) continue;
        const Json *cs = p.get("constantshadervalues");
        if (!cs || cs->type != Json::Obj) continue;
        if (const Json *v = cs->get(key)) return v;
    }
    return nullptr;
}

static bool fb_passes_const_num(const Json *passes, const char *key, double &out) {
    if (!passes || passes->type != Json::Arr) return false;
    for (int pi = (int)passes->a.size() - 1; pi >= 0; pi--) {
        const Json &p = passes->a[(size_t)pi];
        if (p.type != Json::Obj) continue;
        const Json *cs = p.get("constantshadervalues");
        if (!cs || cs->type != Json::Obj) continue;
        const Json *v = cs->get(key);
        if (!v) continue;
        double s = 0.0;
        if (fb_json_num(v, s) && std::isfinite(s)) {
            out = s;
            return true;
        }
    }
    return false;
}

static bool fb_passes_const_vec(const Json *passes, const char *key, double *out, int n) {
    if (!passes || passes->type != Json::Arr) return false;
    for (int pi = (int)passes->a.size() - 1; pi >= 0; pi--) {
        const Json &p = passes->a[(size_t)pi];
        if (p.type != Json::Obj) continue;
        const Json *cs = p.get("constantshadervalues");
        if (!cs || cs->type != Json::Obj) continue;
        const Json *v = cs->get(key);
        if (!v) continue;
        double s = 0.0;
        if (fb_json_num(v, s) && std::isfinite(s)) {
            for (int k = 0; k < n; k++) out[k] = s;
            return true;
        }
        double t[4] = {0, 0, 0, 0};
        int got = fb_json_vec(v, t, n);
        if (got > 0) {
            for (int k = 0; k < n; k++) out[k] = (k < got) ? t[k] : (n == 2 ? t[0] : 0.0);
            return true;
        }
    }
    return false;
}

static bool fb_load_json_vfs(const Vfs &vfs, const std::string &rel, Json &out) {
    std::vector<uint8_t> bytes;
    std::string err;
    if (!fb_vfs_read(vfs, rel, bytes, err)) return false;
    std::string jerr;
    if (!fb_parse_json(bytes.data(), bytes.size(), out, jerr)) return false;
    return out.type == Json::Obj;
}

/* ---- M3.4a clean-room GLSL-subset front-end: AST -> HLSL emitter + CPU reference evaluator ----
 * Subset: uniform sampler2D/float/vec2/vec3/vec4, varying vec2, void main(); statements:
 * typed declarations, = and compound assignments, if/else, return; expressions: literals,
 * identifiers, swizzles, constructors vec2/3/4, texture2D, arithmetic/comparisons/logical,
 * ternary, and functions mix/clamp/dot/length/sin/cos/fract/floor/abs/min/max/pow/sqrt/
 * smoothstep/step. Values are float N-vectors; scalars broadcast. No loops/arrays/matrices. */
struct GlslTok {
    enum Kind { Num, Id, Sym, End } kind = End;
    double num = 0.0;
    std::string s;
};
struct GlslExpr;
struct GlslStmt;
using GlslExprP = std::shared_ptr<GlslExpr>;
using GlslStmtP = std::shared_ptr<GlslStmt>;
struct GlslExpr {
    enum Kind { Num, Ident, Call, Member, Unary, Binary, Ternary, Index, IncDec } kind = Num;
    double num = 0.0;
    std::string s;
    std::vector<GlslExprP> args;
};
struct GlslStmt {
    enum Kind { Decl, Assign, If, Return, Block, For, While, Break, Continue, Discard } kind = Block;
    std::string type, name, op;
    GlslExprP expr;
    GlslExprP index; /* Assign to array[name][index] */
    std::vector<std::string> path; /* M3.4n: struct member path for Assign (name.path... op expr) */
    int array_size = 0; /* Decl: local array size (0 = scalar/vector) */
    GlslStmtP init;     /* For: initializer statement */
    GlslStmtP step;     /* For: step statement */
    std::vector<GlslStmtP> a, b;
};
struct GlslGlobal {
    std::string type, name;
    GlslExprP expr;
};
struct GlslFunc {
    std::string ret_type, name;
    std::vector<std::pair<std::string, std::string>> params; /* (type, name) */
    std::vector<GlslStmtP> body;
};
struct GlslUniformDecl {
    std::string type, name;
    int comps = 1;
    int rows = 1;       /* M3.4i: matrix uniforms (rows = cols = 2/3/4) */
    int array_size = 1; /* M3.4g: uniform arrays (e.g. float u_Kernel[3]) */
};
struct GlslStruct {
    std::string name;
    std::vector<std::pair<std::string, std::string>> fields; /* (type, name) in declaration order */
};
struct GlslProgram {
    std::vector<std::string> samplers; /* M3.4c: sampler2D uniform names in declaration order */
    std::map<std::string, int> sampler_index;
    std::vector<GlslUniformDecl> uniforms;
    std::vector<std::pair<std::string, std::string>> varyings; /* (type, name) */
    std::vector<std::pair<std::string, std::string>> attributes; /* M3.4l: vertex shader inputs (vecN, name) */
    std::vector<GlslStruct> structs; /* M3.4n: user-defined struct declarations */
    std::vector<GlslGlobal> globals; /* M3.4k: `const type name = expr;` at file scope */
    std::vector<GlslFunc> funcs; /* M3.4j: user-defined helper functions (non-main) */
    std::vector<GlslStmtP> body;
};
struct ShaderUniform {
    std::string name;
    int comps = 1;
    int rows = 1; /* M3.4i: >1 for matrix uniforms (val = rows*cols row-major N*N) */
    float val[16] = {}; /* static/base value; updated per frame in LayerLook */
    Timeline anim;   /* M3.4b optional timeline on the uniform value (c0..) */
    PropScript script; /* M3.4b optional SceneScript binding returning the value */
};
struct ShaderArrayUniform {
    std::string name;
    int comps = 1;
    int count = 1;
    std::vector<float> data; /* count * 4 floats (x,y,z,w per element) */
};
struct ShaderExtraTex {
    std::string sampler;          /* sampler2D uniform name (e.g. g_Texture1) */
    std::shared_ptr<Texture> tex; /* extra texture bound to that sampler */
};
struct ShaderFx {
    bool valid = false;
    bool is_vertex = false; /* M3.4l: compiled vertex stage (hlsl entry VSOut main(VSIn)) */
    std::string hlsl;
    std::string sampler_name; /* primary sampler (first declared) = layer / previous pass */
    std::vector<ShaderUniform> uniforms;
    std::vector<ShaderArrayUniform> array_uniforms; /* M3.4g uniform arrays (constant) */
    std::shared_ptr<GlslProgram> prog;
    std::vector<ShaderExtraTex> extra_tex; /* M3.4c extra sampler textures */
    std::shared_ptr<ShaderFx> vertex;      /* M3.4l optional vertex stage attached to a pass */
};

static int glsl_type_comps(const std::string &t) {
    if (t == "float" || t == "int" || t == "bool") return 1;
    if (t == "vec2") return 2;
    if (t == "vec3") return 3;
    if (t == "vec4") return 4;
    return -1;
}
static int glsl_mat_dim(const std::string &t) {
    if (t == "mat2") return 2;
    if (t == "mat3") return 3;
    if (t == "mat4") return 4;
    return 0;
}
static bool glsl_is_type(const std::string &t) { return glsl_type_comps(t) >= 0 || glsl_mat_dim(t) > 0; }
static std::string glsl_hlsl_vec_type(int n) {
    return n <= 1 ? "float" : n == 2 ? "float2" : n == 3 ? "float3" : "float4";
}
static std::string glsl_hlsl_type(const std::string &t) {
    if (t == "vec2") return "float2";
    if (t == "vec3") return "float3";
    if (t == "vec4") return "float4";
    if (t == "mat2") return "float2x2";
    if (t == "mat3") return "float3x3";
    if (t == "mat4") return "float4x4";
    return t;
}
/* M3.4n: struct lookup + HLSL type mapping for struct types (fb_st_<Name>). */
static const GlslStruct *glsl_find_struct(const GlslProgram &prog, const std::string &name) {
    for (const GlslStruct &sd : prog.structs)
        if (sd.name == name) return &sd;
    return nullptr;
}
static const std::string *glsl_field_type(const GlslStruct &sd, const std::string &field) {
    for (const auto &f : sd.fields)
        if (f.second == field) return &f.first;
    return nullptr;
}
static int glsl_field_index(const GlslStruct &sd, const std::string &field) {
    for (size_t i = 0; i < sd.fields.size(); i++)
        if (sd.fields[i].second == field) return (int)i;
    return -1;
}
static std::string glsl_hlsl_type_p(const GlslProgram *prog, const std::string &t) {
    if (prog && glsl_find_struct(*prog, t)) return "fb_st_" + t;
    return glsl_hlsl_type(t);
}

static bool glsl_tokenize(const std::string &src, std::vector<GlslTok> &out, std::string &err) {
    size_t i = 0, n = src.size();
    while (i < n) {
        unsigned char c = (unsigned char)src[i];
        if (std::isspace(c)) {
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            size_t e = src.find("*/", i + 2);
            if (e == std::string::npos) {
                err = "unterminated comment";
                return false;
            }
            i = e + 2;
            continue;
        }
        if (c == '#') {
            while (i < n && src[i] != '\n') i++;
            continue;
        }
        if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)src[i + 1]))) {
            const char *st = src.c_str() + i;
            char *en = nullptr;
            double v = std::strtod(st, &en);
            if (en == st) {
                err = "bad number";
                return false;
            }
            GlslTok t;
            t.kind = GlslTok::Num;
            t.num = v;
            out.push_back(t);
            i = (size_t)(en - src.c_str());
            continue;
        }
        if (std::isalpha(c) || c == '_') {
            size_t st = i++;
            while (i < n && (std::isalnum((unsigned char)src[i]) || src[i] == '_')) i++;
            GlslTok t;
            t.kind = GlslTok::Id;
            t.s = src.substr(st, i - st);
            out.push_back(t);
            continue;
        }
        static const char *two[] = {"++", "--", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", nullptr};
        bool matched = false;
        for (int k = 0; two[k]; k++) {
            if (src.compare(i, 2, two[k]) == 0) {
                GlslTok t;
                t.kind = GlslTok::Sym;
                t.s = two[k];
                out.push_back(t);
                i += 2;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        static const std::string singles = "+-*/(){}[],;.=<>!?:";
        if (singles.find((char)c) != std::string::npos) {
            GlslTok t;
            t.kind = GlslTok::Sym;
            t.s = std::string(1, (char)c);
            out.push_back(t);
            i++;
            continue;
        }
        err = std::string("unexpected character '") + (char)c + "'";
        return false;
    }
    GlslTok e;
    e.kind = GlslTok::End;
    out.push_back(e);
    return true;
}

struct GlslParser {
    const std::vector<GlslTok> *toks = nullptr;
    size_t pos = 0;
    std::string err;
    bool vertex_mode = false; /* M3.4l: accept attribute declarations */
    std::map<std::string, char> local_structs; /* M3.4n: struct names declared so far */
    bool is_type_name(const std::string &t) const {
        return glsl_is_type(t) || local_structs.count(t) != 0;
    }
    const GlslTok &cur() const { return (*toks)[std::min(pos, toks->size() - 1)]; }
    const GlslTok &pk(size_t k) const { return (*toks)[std::min(pos + k, toks->size() - 1)]; }
    bool is_sym(const char *s) const { return cur().kind == GlslTok::Sym && cur().s == s; }
    bool is_id(const char *s) const { return cur().kind == GlslTok::Id && cur().s == s; }
    bool eat(const char *s) {
        if (is_sym(s)) {
            pos++;
            return true;
        }
        return false;
    }
    bool expect(const char *s) {
        if (eat(s)) return true;
        err = std::string("expected '") + s + "'";
        return false;
    }
    GlslExprP mk(GlslExpr::Kind k) {
        auto e = std::make_shared<GlslExpr>();
        e->kind = k;
        return e;
    }
    GlslExprP parse_primary() {
        if (cur().kind == GlslTok::Num) {
            auto e = mk(GlslExpr::Num);
            e->num = cur().num;
            pos++;
            return e;
        }
        if (cur().kind == GlslTok::Id) {
            std::string name = cur().s;
            pos++;
            if (eat("(")) {
                auto e = mk(GlslExpr::Call);
                e->s = name;
                if (!eat(")")) {
                    while (err.empty()) {
                        e->args.push_back(parse_ternary());
                        if (!err.empty()) return e;
                        if (eat(",")) continue;
                        if (expect(")")) break;
                        return e;
                    }
                }
                return e;
            }
            auto e = mk(GlslExpr::Ident);
            e->s = name;
            return e;
        }
        if (eat("(")) {
            auto e = parse_ternary();
            expect(")");
            return e;
        }
        err = "unexpected token in shader expression";
        return mk(GlslExpr::Num);
    }
    GlslExprP parse_postfix() {
        GlslExprP e;
        if (is_sym("++") || is_sym("--")) {
            /* M3.4e prefix increment/decrement on a loop variable. */
            auto u = mk(GlslExpr::IncDec);
            u->s = std::string("pre") + cur().s;
            pos++;
            if (cur().kind != GlslTok::Id) {
                err = "expected identifier after ++/--";
                return u;
            }
            auto id = mk(GlslExpr::Ident);
            id->s = cur().s;
            pos++;
            u->args.push_back(id);
            e = u;
        } else {
            e = parse_primary();
        }
        while (err.empty()) {
            if (eat(".")) {
                if (cur().kind != GlslTok::Id) {
                    err = "expected swizzle after '.'";
                    return e;
                }
                auto m = mk(GlslExpr::Member);
                m->s = cur().s;
                pos++;
                m->args.push_back(e);
                e = m;
            } else if (eat("[")) {
                auto ix = mk(GlslExpr::Index);
                ix->args.push_back(e);
                ix->args.push_back(parse_ternary());
                if (!expect("]")) return ix;
                e = ix;
            } else if (is_sym("++") || is_sym("--")) {
                auto u = mk(GlslExpr::IncDec);
                u->s = std::string("post") + cur().s;
                pos++;
                u->args.push_back(e);
                e = u;
            } else {
                break;
            }
        }
        return e;
    }
    GlslExprP parse_unary() {
        if (is_sym("-") || is_sym("!")) {
            auto e = mk(GlslExpr::Unary);
            e->s = cur().s;
            pos++;
            e->args.push_back(parse_unary());
            return e;
        }
        return parse_postfix();
    }
    GlslExprP parse_mul() {
        auto e = parse_unary();
        while (err.empty() && (is_sym("*") || is_sym("/"))) {
            auto b = mk(GlslExpr::Binary);
            b->s = cur().s;
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_unary());
            e = b;
        }
        return e;
    }
    GlslExprP parse_add() {
        auto e = parse_mul();
        while (err.empty() && (is_sym("+") || is_sym("-"))) {
            auto b = mk(GlslExpr::Binary);
            b->s = cur().s;
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_mul());
            e = b;
        }
        return e;
    }
    GlslExprP parse_rel() {
        auto e = parse_add();
        while (err.empty() && (is_sym("<") || is_sym(">") || is_sym("<=") || is_sym(">="))) {
            auto b = mk(GlslExpr::Binary);
            b->s = cur().s;
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_add());
            e = b;
        }
        return e;
    }
    GlslExprP parse_eq() {
        auto e = parse_rel();
        while (err.empty() && (is_sym("==") || is_sym("!="))) {
            auto b = mk(GlslExpr::Binary);
            b->s = cur().s;
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_rel());
            e = b;
        }
        return e;
    }
    GlslExprP parse_and() {
        auto e = parse_eq();
        while (err.empty() && is_sym("&&")) {
            auto b = mk(GlslExpr::Binary);
            b->s = "&&";
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_eq());
            e = b;
        }
        return e;
    }
    GlslExprP parse_or() {
        auto e = parse_and();
        while (err.empty() && is_sym("||")) {
            auto b = mk(GlslExpr::Binary);
            b->s = "||";
            pos++;
            b->args.push_back(e);
            b->args.push_back(parse_and());
            e = b;
        }
        return e;
    }
    GlslExprP parse_ternary() {
        auto e = parse_or();
        if (err.empty() && eat("?")) {
            auto t = mk(GlslExpr::Ternary);
            t->args.push_back(e);
            t->args.push_back(parse_ternary());
            if (!expect(":")) return t;
            t->args.push_back(parse_ternary());
            return t;
        }
        return e;
    }
    std::vector<GlslStmtP> parse_block() {
        std::vector<GlslStmtP> out;
        if (!expect("{")) return out;
        while (err.empty() && !is_sym("}") && cur().kind != GlslTok::End) {
            auto st = parse_stmt();
            if (st) out.push_back(st);
            if (!err.empty()) return out;
        }
        expect("}");
        return out;
    }
    GlslStmtP parse_stmt() {
        if (is_id("const") && pk(1).kind == GlslTok::Id && is_type_name(pk(1).s)) pos++; /* local const qualifier */
        if (is_sym("{")) {
            auto b = std::make_shared<GlslStmt>();
            b->kind = GlslStmt::Block;
            b->a = parse_block();
            return b;
        }
        if (is_id("for")) {
            /* M3.4e: for (init; cond; step) body — init is a decl/assignment on an int/float. */
            pos++;
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::For;
            if (!expect("(")) return st;
            if (!is_sym(";")) {
                auto ini = std::make_shared<GlslStmt>();
                if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Id && is_type_name(cur().s)) {
                    ini->kind = GlslStmt::Decl;
                    ini->type = cur().s;
                    ini->name = pk(1).s;
                    pos += 2;
                    if (eat("=")) ini->expr = parse_ternary();
                } else if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym &&
                           (pk(1).s == "=" || pk(1).s == "+=" || pk(1).s == "-=" || pk(1).s == "*=" ||
                            pk(1).s == "/=")) {
                    ini->kind = GlslStmt::Assign;
                    ini->name = cur().s;
                    ini->op = pk(1).s;
                    pos += 2;
                    ini->expr = parse_ternary();
                } else {
                    err = "unsupported for initializer";
                    return st;
                }
                st->init = ini;
            }
            if (!expect(";")) return st;
            if (!is_sym(";")) st->expr = parse_ternary();
            if (!expect(";")) return st;
            if (!is_sym(")")) {
                auto sp = std::make_shared<GlslStmt>();
                if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym &&
                    (pk(1).s == "++" || pk(1).s == "--")) {
                    sp->kind = GlslStmt::Assign;
                    sp->name = cur().s;
                    sp->op = pk(1).s == "++" ? "+=" : "-=";
                    pos += 2;
                    auto one = mk(GlslExpr::Num);
                    one->num = 1.0;
                    sp->expr = one;
                } else if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym &&
                           (pk(1).s == "=" || pk(1).s == "+=" || pk(1).s == "-=" || pk(1).s == "*=" ||
                            pk(1).s == "/=")) {
                    sp->kind = GlslStmt::Assign;
                    sp->name = cur().s;
                    sp->op = pk(1).s;
                    pos += 2;
                    sp->expr = parse_ternary();
                } else {
                    err = "unsupported for step";
                    return st;
                }
                st->step = sp;
            }
            if (!expect(")")) return st;
            if (err.empty()) st->a.push_back(parse_stmt());
            return st;
        }
        if (is_id("while")) {
            /* M3.4f: while (cond) body, break/continue/discard statements. */
            pos++;
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::While;
            if (!expect("(")) return st;
            st->expr = parse_ternary();
            if (!expect(")")) return st;
            if (err.empty()) st->a.push_back(parse_stmt());
            return st;
        }
        if (is_id("break") || is_id("continue") || is_id("discard")) {
            auto st = std::make_shared<GlslStmt>();
            st->kind = is_id("break") ? GlslStmt::Break : is_id("continue") ? GlslStmt::Continue : GlslStmt::Discard;
            pos++;
            if (!expect(";")) return st;
            return st;
        }
        if (is_id("if")) {
            pos++;
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::If;
            if (!expect("(")) return st;
            st->expr = parse_ternary();
            if (!expect(")")) return st;
            st->a.push_back(parse_stmt());
            if (is_id("else")) {
                pos++;
                st->b.push_back(parse_stmt());
            }
            return st;
        }
        if (is_id("return")) {
            pos++;
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Return;
            if (!is_sym(";")) st->expr = parse_ternary();
            expect(";");
            return st;
        }
        if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Id && is_type_name(cur().s)) {
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Decl;
            st->type = cur().s;
            st->name = pk(1).s;
            pos += 2;
            if (is_sym("[")) {
                pos++;
                if (cur().kind != GlslTok::Num || cur().num < 1.0 || cur().num > 256.0) {
                    err = "expected local array size";
                    return st;
                }
                st->array_size = (int)cur().num;
                pos++;
                if (!expect("]")) return st;
            }
            if (eat("=")) {
                st->expr = parse_ternary();
            }
            if (!expect(";")) return st;
            return st;
        }
        if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym && pk(1).s == "[") {
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Assign;
            st->name = cur().s;
            pos += 2;
            st->index = parse_ternary();
            if (!expect("]")) return st;
            if (!(cur().kind == GlslTok::Sym &&
                  (cur().s == "=" || cur().s == "+=" || cur().s == "-=" || cur().s == "*=" || cur().s == "/="))) {
                err = "expected assignment after array index";
                return st;
            }
            st->op = cur().s;
            pos++;
            st->expr = parse_ternary();
            if (!expect(";")) return st;
            return st;
        }
        if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym &&
            (pk(1).s == "++" || pk(1).s == "--")) {
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Assign;
            st->name = cur().s;
            st->op = pk(1).s == "++" ? "+=" : "-=";
            pos += 2;
            auto one = mk(GlslExpr::Num);
            one->num = 1.0;
            st->expr = one;
            if (!expect(";")) return st;
            return st;
        }
        if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym && pk(1).s == ".") {
            /* M3.4n: struct member assignment: name.field(.field)* (=|+=|-=|*=|/=) expr; */
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Assign;
            st->name = cur().s;
            pos++;
            while (is_sym(".")) {
                pos++;
                if (cur().kind != GlslTok::Id) {
                    err = "expected struct field name";
                    return st;
                }
                st->path.push_back(cur().s);
                pos++;
            }
            if (!(cur().kind == GlslTok::Sym &&
                  (cur().s == "=" || cur().s == "+=" || cur().s == "-=" || cur().s == "*=" || cur().s == "/="))) {
                err = "expected assignment after struct member";
                return st;
            }
            st->op = cur().s;
            pos++;
            st->expr = parse_ternary();
            if (!expect(";")) return st;
            return st;
        }
        if (cur().kind == GlslTok::Id && pk(1).kind == GlslTok::Sym &&
            (pk(1).s == "=" || pk(1).s == "+=" || pk(1).s == "-=" || pk(1).s == "*=" || pk(1).s == "/=")) {
            auto st = std::make_shared<GlslStmt>();
            st->kind = GlslStmt::Assign;
            st->name = cur().s;
            st->op = pk(1).s;
            pos += 2;
            st->expr = parse_ternary();
            if (!expect(";")) return st;
            return st;
        }
        err = "unsupported statement in shader";
        return nullptr;
    }
};

/* M3.4k/M3.4m: tiny GLSL preprocessor: object-like and function-like `#define` macros,
 * `#undef`, and conditional compilation (#if/#ifdef/#ifndef/#elif/#else/#endif with integer
 * constant expressions incl. defined()); other directive lines are dropped. */
struct GlslMacro {
    bool func = false;
    std::vector<std::string> params;
    std::string body;
};
static std::string glsl_subst_macros(const std::string &line, const std::map<std::string, GlslMacro> &macros,
                                     int depth);

static std::string glsl_subst_params(const std::string &body, const std::vector<std::string> &params,
                                     const std::vector<std::string> &args) {
    auto id0 = [](unsigned char c) { return std::isalpha(c) != 0 || c == '_'; };
    auto idc = [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; };
    std::string out;
    size_t i = 0;
    while (i < body.size()) {
        const unsigned char c = (unsigned char)body[i];
        if (id0(c)) {
            size_t j = i + 1;
            while (j < body.size() && idc((unsigned char)body[j])) j++;
            const std::string id = body.substr(i, j - i);
            bool done = false;
            for (size_t k = 0; k < params.size(); k++) {
                if (params[k] == id) {
                    out += args[k];
                    done = true;
                    break;
                }
            }
            if (!done) out += id;
            i = j;
        } else {
            out += body[i++];
        }
    }
    return out;
}

static std::string glsl_subst_macros(const std::string &line, const std::map<std::string, GlslMacro> &macros,
                                     int depth) {
    if (macros.empty() || depth > 16) return line;
    auto id0 = [](unsigned char c) { return std::isalpha(c) != 0 || c == '_'; };
    auto idc = [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; };
    std::string out;
    size_t i = 0;
    while (i < line.size()) {
        const unsigned char c = (unsigned char)line[i];
        if (id0(c)) {
            size_t j = i + 1;
            while (j < line.size() && idc((unsigned char)line[j])) j++;
            const std::string id = line.substr(i, j - i);
            auto it = macros.find(id);
            if (it == macros.end()) {
                out += id;
                i = j;
                continue;
            }
            const GlslMacro &m = it->second;
            if (!m.func) {
                out += glsl_subst_macros(m.body, macros, depth + 1);
                i = j;
                continue;
            }
            /* Function-like macro: requires a '(' after optional spaces/tabs. */
            size_t k = j;
            while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) k++;
            if (k >= line.size() || line[k] != '(') {
                out += id;
                i = j;
                continue;
            }
            int par = 0;
            std::vector<std::string> args;
            std::string cur;
            size_t p = k + 1;
            bool closed = false;
            for (; p < line.size(); p++) {
                const char ch = line[p];
                if (ch == '(') {
                    par++;
                    cur += ch;
                } else if (ch == ')') {
                    if (par == 0) {
                        args.push_back(cur);
                        closed = true;
                        break;
                    }
                    par--;
                    cur += ch;
                } else if (ch == ',' && par == 0) {
                    args.push_back(cur);
                    cur.clear();
                } else {
                    cur += ch;
                }
            }
            if (!closed) {
                out += id;
                i = j;
                continue;
            }
            if (m.params.empty() && args.size() == 1 && args[0].find_first_not_of(" \t") == std::string::npos)
                args.clear();
            if (args.size() != m.params.size()) {
                out += id;
                i = j;
                continue;
            }
            for (std::string &a1 : args) {
                size_t s = a1.find_first_not_of(" \t");
                size_t e2 = a1.find_last_not_of(" \t");
                a1 = (s == std::string::npos) ? std::string() : a1.substr(s, e2 - s + 1);
                a1 = glsl_subst_macros(a1, macros, depth + 1);
            }
            const std::string exp = glsl_subst_params(m.body, m.params, args);
            out += glsl_subst_macros(exp, macros, depth + 1);
            i = p + 1;
        } else {
            out += line[i++];
        }
    }
    return out;
}

/* Resolve `defined(NAME)` / `defined NAME` in a #if expression to 1/0 before macro expansion. */
static std::string glsl_resolve_defined(const std::string &expr, const std::map<std::string, GlslMacro> &macros) {
    auto id0 = [](unsigned char c) { return std::isalpha(c) != 0 || c == '_'; };
    auto idc = [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; };
    std::string out;
    size_t i = 0;
    while (i < expr.size()) {
        const unsigned char c = (unsigned char)expr[i];
        if (id0(c)) {
            size_t j = i + 1;
            while (j < expr.size() && idc((unsigned char)expr[j])) j++;
            const std::string id = expr.substr(i, j - i);
            if (id == "defined") {
                size_t k = j;
                while (k < expr.size() && (expr[k] == ' ' || expr[k] == '\t')) k++;
                bool paren = false;
                if (k < expr.size() && expr[k] == '(') {
                    paren = true;
                    k++;
                    while (k < expr.size() && (expr[k] == ' ' || expr[k] == '\t')) k++;
                }
                const size_t ns = k;
                while (k < expr.size() && idc((unsigned char)expr[k])) k++;
                const std::string name = expr.substr(ns, k - ns);
                if (paren) {
                    while (k < expr.size() && expr[k] != ')') k++;
                    if (k < expr.size()) k++;
                }
                out += macros.count(name) ? " 1 " : " 0 ";
                i = k;
                continue;
            }
            out += id;
            i = j;
        } else {
            out += expr[i++];
        }
    }
    return out;
}

/* Small integer constant-expression evaluator for #if/#elif (C-like precedence, unknown
 * identifiers evaluate to 0). */
struct GlslPpExpr {
    const std::string &s;
    size_t i = 0;
    bool ok = true;
    explicit GlslPpExpr(const std::string &src) : s(src) {}
    void ws() {
        while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
    }
    bool eat(const char *t) {
        ws();
        const size_t n = strlen(t);
        if (s.compare(i, n, t) == 0) {
            i += n;
            return true;
        }
        return false;
    }
    bool eat1(char c, char not2 = 0) {
        ws();
        if (i < s.size() && s[i] == c && (not2 == 0 || i + 1 >= s.size() || s[i + 1] != not2)) {
            i++;
            return true;
        }
        return false;
    }
    long long parse_or() {
        long long v = parse_and();
        while (eat("||")) {
            const long long r = parse_and();
            v = (v != 0 || r != 0) ? 1 : 0;
        }
        return v;
    }
    long long parse_and() {
        long long v = parse_bitor();
        while (eat("&&")) {
            const long long r = parse_bitor();
            v = (v != 0 && r != 0) ? 1 : 0;
        }
        return v;
    }
    long long parse_bitor() {
        long long v = parse_bitxor();
        while (eat1('|', '|')) v |= parse_bitxor();
        return v;
    }
    long long parse_bitxor() {
        long long v = parse_bitand();
        while (eat1('^')) v ^= parse_bitand();
        return v;
    }
    long long parse_bitand() {
        long long v = parse_eq();
        while (eat1('&', '&')) v &= parse_eq();
        return v;
    }
    long long parse_eq() {
        long long v = parse_rel();
        for (;;) {
            if (eat("==")) v = (v == parse_rel()) ? 1 : 0;
            else if (eat("!=")) v = (v != parse_rel()) ? 1 : 0;
            else break;
        }
        return v;
    }
    long long parse_rel() {
        long long v = parse_shift();
        for (;;) {
            if (eat("<=")) v = (v <= parse_shift()) ? 1 : 0;
            else if (eat(">=")) v = (v >= parse_shift()) ? 1 : 0;
            else if (eat1('<')) v = (v < parse_shift()) ? 1 : 0;
            else if (eat1('>')) v = (v > parse_shift()) ? 1 : 0;
            else break;
        }
        return v;
    }
    long long parse_shift() {
        long long v = parse_add();
        for (;;) {
            if (eat("<<")) v = v << (parse_add() & 63);
            else if (eat(">>")) v = v >> (parse_add() & 63);
            else break;
        }
        return v;
    }
    long long parse_add() {
        long long v = parse_mul();
        for (;;) {
            if (eat1('+')) v += parse_mul();
            else if (eat1('-')) v -= parse_mul();
            else break;
        }
        return v;
    }
    long long parse_mul() {
        long long v = parse_unary();
        for (;;) {
            if (eat1('*')) v *= parse_unary();
            else if (eat1('/')) {
                const long long r = parse_unary();
                v = r ? v / r : 0;
            } else if (eat1('%')) {
                const long long r = parse_unary();
                v = r ? v % r : 0;
            } else {
                break;
            }
        }
        return v;
    }
    long long parse_unary() {
        if (eat1('!')) return parse_unary() == 0 ? 1 : 0;
        if (eat1('~')) return ~parse_unary();
        if (eat1('-')) return -parse_unary();
        if (eat1('+')) return parse_unary();
        return parse_primary();
    }
    long long parse_primary() {
        ws();
        if (i < s.size() && s[i] == '(') {
            i++;
            const long long v = parse_or();
            eat(")");
            return v;
        }
        if (i < s.size() && std::isdigit((unsigned char)s[i])) {
            const char *start = s.c_str() + i;
            char *end = nullptr;
            const long long v = std::strtoll(start, &end, 0);
            if (end && end != start) {
                i = (size_t)(end - s.c_str());
                return v;
            }
        }
        if (i < s.size() && (std::isalpha((unsigned char)s[i]) || s[i] == '_')) {
            while (i < s.size() && (std::isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
            return 0;
        }
        ok = false;
        i = s.size();
        return 0;
    }
};
static long long glsl_eval_pp_cond(const std::string &expr, const std::map<std::string, GlslMacro> &macros) {
    std::string r = glsl_resolve_defined(expr, macros);
    r = glsl_subst_macros(r, macros, 0);
    GlslPpExpr p(r);
    const long long v = p.parse_or();
    return p.ok ? v : 0;
}

static std::string glsl_preprocess(const std::string &src) {
    std::map<std::string, GlslMacro> macros;
    /* Join backslash-continued lines first. */
    std::vector<std::string> lines;
    {
        std::string cur;
        size_t i = 0;
        while (i <= src.size()) {
            size_t e = src.find('\n', i);
            const bool at_end = e == std::string::npos;
            if (at_end) e = src.size();
            std::string line = src.substr(i, e - i);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            i = e + 1;
            if (!line.empty() && line.back() == '\\') {
                line.pop_back();
                cur += line;
                if (at_end) {
                    lines.push_back(cur);
                    cur.clear();
                    break;
                }
                continue;
            }
            cur += line;
            lines.push_back(cur);
            cur.clear();
            if (at_end) break;
        }
    }
    struct PpCond {
        bool parent = true;
        bool active = true;
        bool taken = false;
    };
    std::vector<PpCond> cond;
    auto cur_active = [&]() { return cond.empty() ? true : cond.back().active; };
    std::string out;
    for (const std::string &raw : lines) {
        const size_t p = raw.find_first_not_of(" \t\r");
        if (p != std::string::npos && raw[p] == '#') {
            size_t q = p + 1;
            while (q < raw.size() && (raw[q] == ' ' || raw[q] == '\t')) q++;
            const size_t ns = q;
            while (q < raw.size() && (std::isalnum((unsigned char)raw[q]) || raw[q] == '_')) q++;
            const std::string dir = raw.substr(ns, q - ns);
            std::string rest = raw.substr(q);
            const size_t c1 = rest.find("//");
            if (c1 != std::string::npos) rest.erase(c1);
            const size_t c2 = rest.find("/*");
            if (c2 != std::string::npos) rest.erase(c2);
            auto first_ident = [&](const std::string &s) {
                const size_t a = s.find_first_not_of(" \t\r");
                size_t b = a;
                if (a != std::string::npos)
                    while (b < s.size() && (std::isalnum((unsigned char)s[b]) || s[b] == '_')) b++;
                return a == std::string::npos ? std::string() : s.substr(a, b - a);
            };
            if (dir == "ifdef" || dir == "ifndef" || dir == "if") {
                PpCond c;
                c.parent = cur_active();
                if (!c.parent) {
                    c.active = false;
                    c.taken = true;
                } else if (dir == "if") {
                    const bool v = glsl_eval_pp_cond(rest, macros) != 0;
                    c.active = v;
                    c.taken = v;
                } else {
                    const std::string name = first_ident(rest);
                    bool v = macros.count(name) != 0;
                    if (dir == "ifndef") v = !v;
                    c.active = v;
                    c.taken = v;
                }
                cond.push_back(c);
                out += '\n';
                continue;
            }
            if (dir == "elif") {
                if (!cond.empty()) {
                    PpCond &c = cond.back();
                    if (!c.parent || c.taken) {
                        c.active = false;
                    } else {
                        const bool v = glsl_eval_pp_cond(rest, macros) != 0;
                        c.active = v;
                        if (v) c.taken = true;
                    }
                }
                out += '\n';
                continue;
            }
            if (dir == "else") {
                if (!cond.empty()) {
                    PpCond &c = cond.back();
                    c.active = c.parent && !c.taken;
                    if (c.active) c.taken = true;
                }
                out += '\n';
                continue;
            }
            if (dir == "endif") {
                if (!cond.empty()) cond.pop_back();
                out += '\n';
                continue;
            }
            if (!cur_active()) {
                out += '\n';
                continue;
            }
            if (dir == "define") {
                const size_t a = rest.find_first_not_of(" \t\r");
                if (a != std::string::npos) {
                    size_t b = a;
                    while (b < rest.size() && (std::isalnum((unsigned char)rest[b]) || rest[b] == '_')) b++;
                    const std::string name = rest.substr(a, b - a);
                    if (!name.empty()) {
                        GlslMacro m;
                        if (b < rest.size() && rest[b] == '(') {
                            /* function-like macro: immediately '(' with no whitespace */
                            const size_t close = rest.find(')', b + 1);
                            if (close == std::string::npos) {
                                out += '\n';
                                continue;
                            }
                            m.func = true;
                            const std::string plist = rest.substr(b + 1, close - b - 1);
                            size_t pi = 0;
                            while (pi <= plist.size()) {
                                const size_t ce = plist.find(',', pi);
                                std::string pn =
                                    plist.substr(pi, ce == std::string::npos ? std::string::npos : ce - pi);
                                const size_t s = pn.find_first_not_of(" \t");
                                const size_t e2 = pn.find_last_not_of(" \t");
                                pn = s == std::string::npos ? std::string() : pn.substr(s, e2 - s + 1);
                                if (!pn.empty()) m.params.push_back(pn);
                                if (ce == std::string::npos) break;
                                pi = ce + 1;
                            }
                            rest = rest.substr(close + 1);
                        } else {
                            rest = rest.substr(b);
                        }
                        const size_t bs = rest.find_first_not_of(" \t\r");
                        std::string body = bs == std::string::npos ? std::string() : rest.substr(bs);
                        while (!body.empty() &&
                               (body.back() == ' ' || body.back() == '\t' || body.back() == '\r'))
                            body.pop_back();
                        m.body = body;
                        macros[name] = m;
                    }
                }
                out += '\n';
                continue;
            }
            if (dir == "undef") {
                macros.erase(first_ident(rest));
                out += '\n';
                continue;
            }
            out += '\n';
            continue;
        }
        if (!cur_active()) {
            out += '\n';
            continue;
        }
        out += glsl_subst_macros(raw, macros, 0);
        out += '\n';
    }
    return out;
}

static bool glsl_parse(const std::string &src, GlslProgram &prog, std::string &err, bool vertex_mode = false) {
    std::vector<GlslTok> toks;
    const std::string pp = glsl_preprocess(src);
    if (!glsl_tokenize(pp, toks, err)) return false;
    GlslParser p;
    p.toks = &toks;
    p.vertex_mode = vertex_mode;
    while (p.err.empty() && p.cur().kind != GlslTok::End) {
        if (p.eat(";")) continue;
        if (p.is_id("precision")) {
            while (!p.is_sym(";") && p.cur().kind != GlslTok::End) p.pos++;
            p.eat(";");
            continue;
        }
        if (p.is_id("attribute")) {
            /* M3.4l: vertex shader input declaration. */
            p.pos++;
            const std::string atype = p.cur().kind == GlslTok::Id ? p.cur().s : std::string();
            p.pos++;
            if (!p.vertex_mode) {
                err = "attribute is only valid in vertex shaders";
                return false;
            }
            if (atype != "vec2" && atype != "vec3" && atype != "vec4") {
                err = "unsupported attribute type '" + atype + "'";
                return false;
            }
            if (p.cur().kind != GlslTok::Id) {
                err = "expected attribute name";
                return false;
            }
            const std::string aname = p.cur().s;
            p.pos++;
            if (!p.expect(";")) break;
            prog.attributes.push_back({atype, aname});
            continue;
        }
        if (p.is_id("uniform")) {
            p.pos++;
            if (p.cur().kind != GlslTok::Id) {
                err = "expected uniform type";
                return false;
            }
            const std::string type = p.cur().s;
            p.pos++;
            if (p.cur().kind != GlslTok::Id) {
                err = "expected uniform name";
                return false;
            }
            const std::string name = p.cur().s;
            p.pos++;
            int array_size = 1;
            if (p.is_sym("[")) {
                p.pos++;
                if (p.cur().kind != GlslTok::Num || p.cur().num < 1.0 || p.cur().num > 32.0) {
                    err = "expected uniform array size";
                    return false;
                }
                array_size = (int)p.cur().num;
                p.pos++;
                if (!p.expect("]")) break;
            }
            if (type == "sampler2D") {
                if (array_size > 1) {
                    err = "sampler2D arrays are not supported";
                    return false;
                }
                if (prog.samplers.size() >= 4) {
                    err = "too many sampler2D uniforms (max 4)";
                    return false;
                }
                prog.sampler_index[name] = (int)prog.samplers.size();
                prog.samplers.push_back(name);
            } else {
                const int md = glsl_mat_dim(type);
                const int comps = md > 0 ? md : glsl_type_comps(type);
                if (comps < 0) {
                    err = "unsupported uniform type '" + type + "'";
                    return false;
                }
                if (md > 0 && array_size > 1) {
                    err = "matrix uniform arrays are not supported";
                    return false;
                }
                GlslUniformDecl u;
                u.type = type;
                u.name = name;
                u.comps = comps;
                u.rows = md > 0 ? md : 1;
                u.array_size = array_size;
                prog.uniforms.push_back(u);
            }
            if (!p.expect(";")) break;
            continue;
        }
        if (p.is_id("varying")) {
            p.pos++;
            const std::string type = p.cur().kind == GlslTok::Id ? p.cur().s : std::string();
            p.pos++;
            if (type != "vec2" || p.cur().kind != GlslTok::Id) {
                err = "only 'varying vec2 <name>;' is supported";
                return false;
            }
            prog.varyings.push_back({type, p.cur().s});
            p.pos++;
            if (!p.expect(";")) break;
            continue;
        }
        if (p.is_id("struct")) {
            /* M3.4n: top-level struct declaration: struct Name { type field; ... }; */
            p.pos++;
            if (p.cur().kind != GlslTok::Id) {
                err = "expected struct name";
                return false;
            }
            GlslStruct sd;
            sd.name = p.cur().s;
            p.pos++;
            if (!p.expect("{")) break;
            while (p.err.empty() && !p.is_sym("}") && p.cur().kind != GlslTok::End) {
                if (p.cur().kind != GlslTok::Id) {
                    err = "expected struct field type";
                    return false;
                }
                const std::string ftype = p.cur().s;
                p.pos++;
                if (!p.is_type_name(ftype)) {
                    err = "unsupported struct field type '" + ftype + "'";
                    return false;
                }
                if (p.cur().kind != GlslTok::Id) {
                    err = "expected struct field name";
                    return false;
                }
                const std::string fname = p.cur().s;
                p.pos++;
                if (!p.expect(";")) break;
                sd.fields.push_back({ftype, fname});
            }
            if (!p.err.empty()) {
                err = p.err;
                return false;
            }
            if (!p.expect("}")) break;
            if (!p.expect(";")) break;
            if (sd.fields.empty()) {
                err = "empty struct '" + sd.name + "'";
                return false;
            }
            p.local_structs[sd.name] = 1;
            prog.structs.push_back(std::move(sd));
            continue;
        }
        if (p.is_id("const")) {
            /* M3.4k: file-scope constant: const <type> NAME = expr; */
            p.pos++;
            if (p.cur().kind != GlslTok::Id || !p.is_type_name(p.cur().s)) {
                err = "expected const type";
                return false;
            }
            const std::string ctype = p.cur().s;
            p.pos++;
            if (p.cur().kind != GlslTok::Id) {
                err = "expected const name";
                return false;
            }
            const std::string cname = p.cur().s;
            p.pos++;
            if (!p.expect("=")) break;
            GlslGlobal g;
            g.type = ctype;
            g.name = cname;
            g.expr = p.parse_ternary();
            if (!p.err.empty()) {
                err = p.err;
                return false;
            }
            if (!p.expect(";")) break;
            prog.globals.push_back(std::move(g));
            continue;
        }
        if ((p.cur().kind == GlslTok::Id && p.is_type_name(p.cur().s)) || p.is_id("void")) {
            /* M3.4j: top-level function definitions: void main() or typed helper functions. */
            const std::string rtype = p.cur().s;
            p.pos++;
            if (p.cur().kind != GlslTok::Id) {
                err = "expected function name";
                return false;
            }
            const std::string fname = p.cur().s;
            p.pos++;
            if (!p.expect("(")) break;
            std::vector<std::pair<std::string, std::string>> params;
            if (!p.is_sym(")")) {
                for (;;) {
                    if (p.is_id("const")) p.pos++;
                    if (p.cur().kind != GlslTok::Id || !p.is_type_name(p.cur().s)) {
                        err = "expected parameter type";
                        return false;
                    }
                    const std::string ptype = p.cur().s;
                    p.pos++;
                    if (p.cur().kind != GlslTok::Id) {
                        err = "expected parameter name";
                        return false;
                    }
                    const std::string pname = p.cur().s;
                    p.pos++;
                    params.push_back({ptype, pname});
                    if (p.is_sym(",")) {
                        p.pos++;
                        continue;
                    }
                    break;
                }
            }
            if (!p.expect(")")) break;
            std::vector<GlslStmtP> fbody = p.parse_block();
            if (!p.err.empty()) {
                err = p.err;
                return false;
            }
            if (fname == "main") {
                if (!params.empty()) {
                    err = "main takes no parameters";
                    return false;
                }
                if (!prog.body.empty()) {
                    err = "duplicate main()";
                    return false;
                }
                prog.body = std::move(fbody);
            } else {
                if (rtype == "void") {
                    err = "void helper functions are not supported";
                    return false;
                }
                GlslFunc f;
                f.ret_type = rtype;
                f.name = fname;
                f.params = std::move(params);
                f.body = std::move(fbody);
                prog.funcs.push_back(std::move(f));
            }
            continue;
        }
        err = "unsupported top-level shader token '" + p.cur().s + "'";
        return false;
    }
    if (!p.err.empty()) {
        err = p.err;
        return false;
    }
    return true;
}

static int glsl_infer_len(const std::string &t) {
    if (t == "vec2") return 2;
    if (t == "vec3") return 3;
    if (t == "vec4") return 4;
    if (t == "mat2") return 2;
    if (t == "mat3") return 3;
    if (t == "mat4") return 4;
    return 1;
}
static std::string glsl_type_of(const GlslExpr &e, const GlslProgram *prog,
                                const std::map<std::string, std::string> &tv) {
    switch (e.kind) {
    case GlslExpr::Num: return "float";
    case GlslExpr::Ident: {
        if (e.s == "gl_FragCoord" || e.s == "gl_FragColor" || e.s == "gl_Position") return "vec4";
        auto it = tv.find(e.s);
        if (it != tv.end()) return it->second;
        if (prog)
            for (const auto &g : prog->globals)
                if (g.name == e.s) return g.type;
        if (prog)
            for (const auto &u : prog->uniforms)
                if (u.name == e.s) return u.type;
        return "float";
    }
    case GlslExpr::Member: {
        const std::string bt = glsl_type_of(*e.args[0], prog, tv);
        if (prog) {
            if (const GlslStruct *sd = glsl_find_struct(*prog, bt)) {
                if (const std::string *ft = glsl_field_type(*sd, e.s)) return *ft;
                return "float";
            }
        }
        const int len = (int)e.s.size();
        return len <= 1 ? "float" : len == 2 ? "vec2" : len == 3 ? "vec3" : "vec4";
    }
    case GlslExpr::Index: {
        const std::string bt = glsl_type_of(*e.args[0], prog, tv);
        const int bm = glsl_mat_dim(bt);
        if (bm) return bm == 2 ? "vec2" : bm == 3 ? "vec3" : "vec4";
        return bt;
    }
    case GlslExpr::Unary: return e.s == "!" ? "bool" : glsl_type_of(*e.args[0], prog, tv);
    case GlslExpr::IncDec: return glsl_type_of(*e.args[0], prog, tv);
    case GlslExpr::Ternary: return glsl_type_of(*e.args[1], prog, tv);
    case GlslExpr::Binary: {
        const std::string lt = glsl_type_of(*e.args[0], prog, tv);
        const std::string rt = glsl_type_of(*e.args[1], prog, tv);
        if (e.s == "<" || e.s == ">" || e.s == "<=" || e.s == ">=" || e.s == "==" || e.s == "!=" ||
            e.s == "&&" || e.s == "||")
            return "bool";
        const int lm = glsl_mat_dim(lt), rm = glsl_mat_dim(rt);
        if (e.s == "*") {
            if (lm && rm) return lm == rm ? lt : "float";
            if (lm && glsl_infer_len(rt) == lm && rt.compare(0, 3, "vec") == 0) return rt;
            if (rm && glsl_infer_len(lt) == rm && lt.compare(0, 3, "vec") == 0) return lt;
        }
        if (lm || rm) return lm ? lt : rt;
        const int n = std::max(glsl_infer_len(lt), glsl_infer_len(rt));
        return n == 1 ? "float" : n == 2 ? "vec2" : n == 3 ? "vec3" : "vec4";
    }
    case GlslExpr::Call: {
        if (e.s == "vec2") return "vec2";
        if (e.s == "vec3") return "vec3";
        if (e.s == "vec4") return "vec4";
        if (glsl_mat_dim(e.s)) return e.s;
        if (e.s == "texture2D") return "vec4";
        if (e.s == "length" || e.s == "dot" || e.s == "distance" || e.s == "float" || e.s == "int" ||
            e.s == "acos" || e.s == "asin" || e.s == "exp" || e.s == "exp2" || e.s == "log" || e.s == "log2" ||
            e.s == "sign" || e.s == "round" || e.s == "fract" || e.s == "floor" || e.s == "abs" || e.s == "sqrt" ||
            e.s == "sin" || e.s == "cos" || e.s == "tan")
            return "float";
        if (e.s == "atan" && e.args.size() == 1) return "float";
        if (e.s == "normalize" || e.s == "reflect" || e.s == "clamp" || e.s == "mix" || e.s == "mod" ||
            e.s == "atan" || e.s == "min" || e.s == "max" || e.s == "pow" || e.s == "step" || e.s == "smoothstep") {
            if (!e.args.empty()) return glsl_type_of(*e.args[0], prog, tv);
            return "float";
        }
        if (prog) {
            if (glsl_find_struct(*prog, e.s)) return e.s;
            for (const GlslFunc &f : prog->funcs)
                if (f.name == e.s) return f.ret_type;
        }
        return "float";
    }
    }
    return "float";
}

static void glsl_emit_expr(const GlslExpr &e, std::string &out, const GlslProgram *prog,
                           const std::map<std::string, std::string> &tv) {
    switch (e.kind) {
    case GlslExpr::Num: {
        char b[48];
        snprintf(b, sizeof(b), "%.9g", e.num);
        out += b;
        if (!strchr(b, '.') && !strchr(b, 'e') && !strchr(b, 'E')) out += ".0";
        break;
    }
    case GlslExpr::Ident: out += (e.s == "gl_FragColor" ? "fb_out" : e.s); break;
    case GlslExpr::Index: {
        const std::string bt = glsl_type_of(*e.args[0], prog, tv);
        const int bm = glsl_mat_dim(bt);
        if (bm) {
            /* M3.4i: GLSL m[i] is column i; HLSL m[i] is row i, so gather columns explicitly. */
            out += bm == 2 ? "fb_col(" : bm == 3 ? "fb_col3(" : "fb_col4(";
            glsl_emit_expr(*e.args[0], out, prog, tv);
            out += ", ";
            glsl_emit_expr(*e.args[1], out, prog, tv);
            out += ')';
            break;
        }
        glsl_emit_expr(*e.args[0], out, prog, tv);
        out += '[';
        glsl_emit_expr(*e.args[1], out, prog, tv);
        out += ']';
        break;
    }
    case GlslExpr::IncDec: {
        const std::string op = e.s.size() >= 2 ? e.s.substr(e.s.size() - 2) : std::string("++");
        const bool pre = e.s.rfind("pre", 0) == 0;
        if (pre) out += op;
        glsl_emit_expr(*e.args[0], out, prog, tv);
        if (!pre) out += op;
        break;
    }
    case GlslExpr::Member:
        glsl_emit_expr(*e.args[0], out, prog, tv);
        out += '.';
        out += e.s;
        break;
    case GlslExpr::Unary:
        out += e.s;
        out += '(';
        glsl_emit_expr(*e.args[0], out, prog, tv);
        out += ')';
        break;
    case GlslExpr::Binary: {
        const std::string lt = glsl_type_of(*e.args[0], prog, tv);
        const std::string rt = glsl_type_of(*e.args[1], prog, tv);
        if (e.s == "*" && (glsl_mat_dim(lt) || glsl_mat_dim(rt))) {
            /* M3.4h: matrix products use HLSL mul() (same operand order as GLSL). */
            out += "mul(";
            glsl_emit_expr(*e.args[0], out, prog, tv);
            out += ", ";
            glsl_emit_expr(*e.args[1], out, prog, tv);
            out += ')';
            break;
        }
        out += '(';
        glsl_emit_expr(*e.args[0], out, prog, tv);
        out += ' ';
        out += e.s;
        out += ' ';
        glsl_emit_expr(*e.args[1], out, prog, tv);
        out += ')';
        break;
    }
    case GlslExpr::Ternary:
        out += '(';
        glsl_emit_expr(*e.args[0], out, prog, tv);
        out += " ? ";
        glsl_emit_expr(*e.args[1], out, prog, tv);
        out += " : ";
        glsl_emit_expr(*e.args[2], out, prog, tv);
        out += ')';
        break;
    case GlslExpr::Call: {
        if (e.s == "texture2D" && e.args.size() >= 2 && e.args[0]->kind == GlslExpr::Ident) {
            out += e.args[0]->s;
            out += ".Sample(smp0, ";
            glsl_emit_expr(*e.args[1], out, prog, tv);
            out += ')';
            break;
        }
        if ((e.s == "float" || e.s == "int") && e.args.size() == 1) {
            /* scalar conversion cast, e.g. float(i) in loop index arithmetic */
            out += "((";
            out += e.s;
            out += ")(";
            glsl_emit_expr(*e.args[0], out, prog, tv);
            out += "))";
            break;
        }
        if ((e.s == "vec2" || e.s == "vec3" || e.s == "vec4") && e.args.size() == 1) {
            /* GLSL vecN(scalar) splat: HLSL vector constructors reject a single scalar, but a
             * vector cast replicates it (and is identity for vecN(vecN)). */
            const char *ht = e.s == "vec2" ? "float2" : e.s == "vec3" ? "float3" : "float4";
            out += "((";
            out += ht;
            out += ")(";
            glsl_emit_expr(*e.args[0], out, prog, tv);
            out += "))";
            break;
        }
        const int md = glsl_mat_dim(e.s);
        if (md) {
            /* M3.4i: matN(1 scalar)=diagonal, matN(N vecN)=columns, matN(N*N scalars)=column-major. */
            const int nargs = (int)e.args.size();
            const int suffix = nargs == 1 ? 1 : nargs == md ? md : md * md;
            out += "fb_" + e.s + "_" + std::to_string(suffix) + "(";
            for (size_t i = 0; i < e.args.size(); i++) {
                if (i) out += ", ";
                glsl_emit_expr(*e.args[i], out, prog, tv);
            }
            out += ')';
            break;
        }
        std::string name = e.s;
        if (name == "vec2") name = "float2";
        else if (name == "vec3") name = "float3";
        else if (name == "vec4") name = "float4";
        else if (name == "mix") name = "lerp";
        else if (name == "fract") name = "frac";
        else if (name == "mod") name = "fb_mod";
        else if (name == "atan" && e.args.size() >= 2) name = "atan2";
        if (prog) {
            if (glsl_find_struct(*prog, e.s)) {
                name = "fb_mk_" + e.s; /* M3.4n: struct constructor helper */
            } else {
                for (const GlslFunc &f : prog->funcs) {
                    if (f.name == e.s) {
                        name = "fb_fn_" + e.s; /* M3.4j: user-defined function call */
                        break;
                    }
                }
            }
        }
        out += name;
        out += '(';
        for (size_t i = 0; i < e.args.size(); i++) {
            if (i) out += ", ";
            glsl_emit_expr(*e.args[i], out, prog, tv);
        }
        out += ')';
        break;
    }
    }
}

static void glsl_emit_inline_stmt(const GlslStmt &st, std::string &out, const GlslProgram *prog,
                                  const std::map<std::string, std::string> &tv) {
    if (st.kind == GlslStmt::Decl) {
        out += glsl_hlsl_type_p(prog, st.type) + " " + st.name;
        if (st.expr) {
            out += " = ";
            glsl_emit_expr(*st.expr, out, prog, tv);
        }
    } else if (st.kind == GlslStmt::Assign) {
        out += st.name;
        for (const std::string &f : st.path) out += "." + f;
        if (st.index) {
            out += '[';
            glsl_emit_expr(*st.index, out, prog, tv);
            out += ']';
        }
        out += " " + st.op + " ";
        glsl_emit_expr(*st.expr, out, prog, tv);
    }
}

static void glsl_emit_stmt(const GlslStmt &st, std::string &out, const std::string &ind,
                           const GlslProgram *prog, std::map<std::string, std::string> &tv) {
    switch (st.kind) {
    case GlslStmt::Decl:
        out += ind + glsl_hlsl_type_p(prog, st.type) + " " + st.name;
        if (st.array_size > 0) {
            out += "[" + std::to_string(st.array_size) + "]";
        } else if (st.expr) {
            out += " = ";
            glsl_emit_expr(*st.expr, out, prog, tv);
        }
        out += ";\n";
        if (st.array_size <= 0) tv[st.name] = st.type;
        break;
    case GlslStmt::Assign:
        out += ind + (st.name == "gl_FragColor" && st.path.empty() ? "fb_out" : st.name);
        for (const std::string &f : st.path) out += "." + f;
        if (st.index) {
            out += '[';
            glsl_emit_expr(*st.index, out, prog, tv);
            out += ']';
        }
        out += " " + st.op + " ";
        glsl_emit_expr(*st.expr, out, prog, tv);
        out += ";\n";
        break;
    case GlslStmt::For: {
        out += ind + "for (";
        if (st.init) glsl_emit_inline_stmt(*st.init, out, prog, tv);
        out += "; ";
        if (st.expr) glsl_emit_expr(*st.expr, out, prog, tv);
        out += "; ";
        if (st.step) glsl_emit_inline_stmt(*st.step, out, prog, tv);
        out += ") {\n";
        if (!st.a.empty()) {
            const GlslStmt &body = *st.a[0];
            if (body.kind == GlslStmt::Block) {
                for (const auto &s : body.a) glsl_emit_stmt(*s, out, ind + "    ", prog, tv);
            } else {
                glsl_emit_stmt(body, out, ind + "    ", prog, tv);
            }
        }
        out += ind + "}\n";
        break;
    }
    case GlslStmt::Return:
        out += ind + "return ";
        if (st.expr) glsl_emit_expr(*st.expr, out, prog, tv);
        else out += "fb_out";
        out += ";\n";
        break;
    case GlslStmt::If: {
        out += ind + "if (";
        glsl_emit_expr(*st.expr, out, prog, tv);
        out += ") {\n";
        for (const auto &s : st.a) glsl_emit_stmt(*s, out, ind + "    ", prog, tv);
        out += ind + "}";
        if (!st.b.empty()) {
            out += " else {\n";
            for (const auto &s : st.b) glsl_emit_stmt(*s, out, ind + "    ", prog, tv);
            out += ind + "}";
        }
        out += "\n";
        break;
    }
    case GlslStmt::While: {
        out += ind + "while (";
        glsl_emit_expr(*st.expr, out, prog, tv);
        out += ") {\n";
        if (!st.a.empty()) {
            const GlslStmt &body = *st.a[0];
            if (body.kind == GlslStmt::Block) {
                for (const auto &s : body.a) glsl_emit_stmt(*s, out, ind + "    ", prog, tv);
            } else {
                glsl_emit_stmt(body, out, ind + "    ", prog, tv);
            }
        }
        out += ind + "}\n";
        break;
    }
    case GlslStmt::Break: out += ind + "break;\n"; break;
    case GlslStmt::Continue: out += ind + "continue;\n"; break;
    case GlslStmt::Discard: out += ind + "discard;\n"; break;
    case GlslStmt::Block:
        out += ind + "{\n";
        for (const auto &s : st.a) glsl_emit_stmt(*s, out, ind + "    ", prog, tv);
        out += ind + "}\n";
        break;
    }
}

/* M3.4l: HLSL helper functions shared by fragment and vertex shader compiles. */
static std::string glsl_hlsl_helpers() {
    std::string h;
    h += "float fb_mod(float x, float y) { return x - y * floor(x / y); }\n";
    h += "float2 fb_mod(float2 x, float2 y) { return x - y * floor(x / y); }\n";
    h += "float3 fb_mod(float3 x, float3 y) { return x - y * floor(x / y); }\n";
    h += "float4 fb_mod(float4 x, float4 y) { return x - y * floor(x / y); }\n";
    h += "float2x2 fb_mat2_4(float a, float b, float c, float d) { float2x2 m; m[0] = float2(a, c); m[1] = float2(b, d); return m; }\n";
    h += "float2x2 fb_mat2_2(float2 c0, float2 c1) { float2x2 m; m[0] = float2(c0.x, c1.x); m[1] = float2(c0.y, c1.y); return m; }\n";
    h += "float2x2 fb_mat2_1(float s) { float2x2 m; m[0] = float2(s, 0.0); m[1] = float2(0.0, s); return m; }\n";
    h += "float2 fb_col(float2x2 m, int i) { return i == 0 ? float2(m[0].x, m[1].x) : float2(m[0].y, m[1].y); }\n";
    h += "float3x3 fb_mat3_9(float a, float b, float c, float d, float e, float f, float g, float h, float i) { float3x3 m; m[0] = float3(a, d, g); m[1] = float3(b, e, h); m[2] = float3(c, f, i); return m; }\n";
    h += "float3x3 fb_mat3_3(float3 c0, float3 c1, float3 c2) { float3x3 m; m[0] = float3(c0.x, c1.x, c2.x); m[1] = float3(c0.y, c1.y, c2.y); m[2] = float3(c0.z, c1.z, c2.z); return m; }\n";
    h += "float3x3 fb_mat3_1(float s) { float3x3 m; m[0] = float3(s, 0.0, 0.0); m[1] = float3(0.0, s, 0.0); m[2] = float3(0.0, 0.0, s); return m; }\n";
    h += "float3 fb_col3(float3x3 m, int i) { return i == 0 ? float3(m[0].x, m[1].x, m[2].x) : i == 1 ? float3(m[0].y, m[1].y, m[2].y) : float3(m[0].z, m[1].z, m[2].z); }\n";
    h += "float4x4 fb_mat4_16(float a0, float a1, float a2, float a3, float a4, float a5, float a6, float a7, float a8, float a9, float a10, float a11, float a12, float a13, float a14, float a15) { float4x4 m; m[0] = float4(a0, a4, a8, a12); m[1] = float4(a1, a5, a9, a13); m[2] = float4(a2, a6, a10, a14); m[3] = float4(a3, a7, a11, a15); return m; }\n";
    h += "float4x4 fb_mat4_4(float4 c0, float4 c1, float4 c2, float4 c3) { float4x4 m; m[0] = float4(c0.x, c1.x, c2.x, c3.x); m[1] = float4(c0.y, c1.y, c2.y, c3.y); m[2] = float4(c0.z, c1.z, c2.z, c3.z); m[3] = float4(c0.w, c1.w, c2.w, c3.w); return m; }\n";
    h += "float4x4 fb_mat4_1(float s) { float4x4 m; m[0] = float4(s, 0.0, 0.0, 0.0); m[1] = float4(0.0, s, 0.0, 0.0); m[2] = float4(0.0, 0.0, s, 0.0); m[3] = float4(0.0, 0.0, 0.0, s); return m; }\n";
    h += "float4 fb_col4(float4x4 m, int i) { return i == 0 ? float4(m[0].x, m[1].x, m[2].x, m[3].x) : i == 1 ? float4(m[0].y, m[1].y, m[2].y, m[3].y) : i == 2 ? float4(m[0].z, m[1].z, m[2].z, m[3].z) : float4(m[0].w, m[1].w, m[2].w, m[3].w); }\n";
    return h;
}

/* Emits local HLSL declarations for the uniforms (scalars/vectors, row-per-slot matrices,
 * constant array uniforms) from the cbuffer slots shu0.. in declaration order. */
static void glsl_hlsl_uniform_locals(const ShaderFx &fx, std::string &h) {
    int slot = 0;
    for (size_t i = 0; i < fx.uniforms.size(); i++) {
        const ShaderUniform &u = fx.uniforms[i];
        if (u.rows > 1) {
            /* M3.4i: matrix uniform; cbuffer row r occupies one float4 slot (row r of the matrix). */
            h += "    " + glsl_hlsl_type("mat" + std::to_string(u.rows)) + " " + u.name + ";\n";
            for (int r = 0; r < u.rows; r++) {
                const std::string sw = u.rows == 2 ? ".xy" : u.rows == 3 ? ".xyz" : "";
                h += "    " + u.name + "[" + std::to_string(r) + "] = shu" + std::to_string(slot++) + sw + ";\n";
            }
            continue;
        }
        const char *sw = u.comps == 1 ? ".x" : u.comps == 2 ? ".xy" : u.comps == 3 ? ".xyz" : "";
        const std::string type = u.comps == 1 ? "float" : u.comps == 2 ? "float2" : u.comps == 3 ? "float3" : "float4";
        h += "    " + type + " " + u.name + " = shu" + std::to_string(slot++) + sw + ";\n";
    }
    for (const ShaderArrayUniform &au : fx.array_uniforms) {
        const char *sw = au.comps == 1 ? ".x" : au.comps == 2 ? ".xy" : au.comps == 3 ? ".xyz" : "";
        const std::string type =
            au.comps == 1 ? "float" : au.comps == 2 ? "float2" : au.comps == 3 ? "float3" : "float4";
        h += "    " + type + " " + au.name + "[" + std::to_string(au.count) + "];\n";
        for (int e = 0; e < au.count; e++)
            h += "    " + au.name + "[" + std::to_string(e) + "] = shu" + std::to_string(slot++) + sw + ";\n";
    }
}

/* M3.4n: HLSL struct definitions + constructor helpers (fb_st_<Name>, fb_mk_<Name>). */
static std::string glsl_hlsl_structs(const GlslProgram &prog) {
    std::string h;
    for (const GlslStruct &sd : prog.structs) {
        h += "struct fb_st_" + sd.name + " {\n";
        for (const auto &f : sd.fields) h += "    " + glsl_hlsl_type_p(&prog, f.first) + " " + f.second + ";\n";
        h += "};\n";
        h += "fb_st_" + sd.name + " fb_mk_" + sd.name + "(";
        for (size_t i = 0; i < sd.fields.size(); i++) {
            if (i) h += ", ";
            h += glsl_hlsl_type_p(&prog, sd.fields[i].first) + " p" + std::to_string(i);
        }
        h += ") { fb_st_" + sd.name + " s;";
        for (size_t i = 0; i < sd.fields.size(); i++) h += " s." + sd.fields[i].second + " = p" + std::to_string(i) + ";";
        h += " return s; }\n";
    }
    return h;
}

static bool glsl_compile_shaderfx(const std::string &src, ShaderFx &fx, std::string &err) {
    GlslProgram prog;
    if (!glsl_parse(src, prog, err)) return false;
    if (!prog.attributes.empty()) {
        err = "attribute outside vertex shader";
        return false;
    }
    if (prog.samplers.empty()) {
        err = "missing uniform sampler2D";
        return false;
    }
    if (prog.body.empty()) {
        err = "missing void main()";
        return false;
    }
    ShaderFx out;
    out.sampler_name = prog.samplers[0];
    for (const auto &u : prog.uniforms) {
        if (u.array_size > 1) {
            ShaderArrayUniform au;
            au.name = u.name;
            au.comps = u.comps;
            au.count = u.array_size;
            au.data.assign((size_t)au.count * 4, 0.0f);
            out.array_uniforms.push_back(std::move(au));
        } else {
            ShaderUniform su;
            su.name = u.name;
            su.comps = u.comps;
            su.rows = u.rows;
            out.uniforms.push_back(su);
        }
    }
    int slots = 0;
    for (const ShaderUniform &su : out.uniforms) slots += su.rows;
    for (const ShaderArrayUniform &au : out.array_uniforms) slots += au.count;
    if (slots > 16) {
        err = "too many uniform slots (max 16)";
        return false;
    }
    std::string h;
    h += "cbuffer ShaderParams : register(b0) {\n";
    for (int i = 0; i < slots; i++) h += "    float4 shu" + std::to_string(i) + ";\n";
    h += "};\n";
    if (!prog.samplers.empty()) {
        for (size_t i = 0; i < prog.samplers.size(); i++)
            h += "Texture2D " + prog.samplers[i] + " : register(t" + std::to_string(i) + ");\n";
    }
    h += "SamplerState smp0 : register(s0);\n";
    h += glsl_hlsl_helpers();
    h += glsl_hlsl_structs(prog);
    /* M3.4k: file-scope const declarations (static const in HLSL, evaluated in program order). */
    {
        std::map<std::string, std::string> gtv;
        for (const GlslGlobal &g : prog.globals) {
            h += "static const " + glsl_hlsl_type_p(&prog, g.type) + " " + g.name + " = ";
            if (g.expr) glsl_emit_expr(*g.expr, h, &prog, gtv);
            else h += "0";
            h += ";\n";
            gtv[g.name] = g.type;
        }
    }
    /* M3.4j: user-defined helper functions at global scope (before the entry point). */
    for (const GlslFunc &f : prog.funcs) {
        std::map<std::string, std::string> ftv;
        h += glsl_hlsl_type_p(&prog, f.ret_type) + " fb_fn_" + f.name + "(";
        for (size_t pi = 0; pi < f.params.size(); pi++) {
            if (pi) h += ", ";
            h += glsl_hlsl_type_p(&prog, f.params[pi].first) + " " + f.params[pi].second;
            ftv[f.params[pi].second] = f.params[pi].first;
        }
        h += ") {\n";
        for (const auto &st : f.body) glsl_emit_stmt(*st, h, "    ", &prog, ftv);
        h += "}\n";
    }
    h += "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n";
    h += "float4 main(PSIn i) : SV_Target {\n";
    for (const auto &v : prog.varyings) h += "    float2 " + v.second + " = i.uv;\n";
    glsl_hlsl_uniform_locals(out, h);
    h += "    float4 gl_FragCoord = float4(i.pos.xy, 0.0, 1.0);\n";
    h += "    float4 fb_out = float4(0.0, 0.0, 0.0, 0.0);\n";
    std::map<std::string, std::string> type_vars;
    for (const auto &st : prog.body) glsl_emit_stmt(*st, h, "    ", &prog, type_vars);
    h += "    return fb_out;\n}\n";
    out.hlsl = h;
    out.prog = std::make_shared<GlslProgram>(std::move(prog));
    out.valid = true;
    fx = std::move(out);
    return true;
}

/* M3.4l: compile a vertex-stage shader (fullscreen quad pass): attributes map from the quad
 * vertex (a_Position = NDC xy, a_TexCoord = uv, a_Color = col); gl_Position is written and the
 * first varying vec2 is returned as TEXCOORD0 (consumed by the fragment stage's varyings). */
static bool glsl_compile_vertexfx(const std::string &src, ShaderFx &fx, std::string &err) {
    GlslProgram prog;
    if (!glsl_parse(src, prog, err, true)) return false;
    if (prog.body.empty()) {
        err = "missing void main()";
        return false;
    }
    if (!prog.samplers.empty()) {
        err = "sampler2D uniforms are not supported in vertex shaders";
        return false;
    }
    ShaderFx out;
    out.is_vertex = true;
    for (const auto &u : prog.uniforms) {
        if (u.array_size > 1) {
            ShaderArrayUniform au;
            au.name = u.name;
            au.comps = u.comps;
            au.count = u.array_size;
            au.data.assign((size_t)au.count * 4, 0.0f);
            out.array_uniforms.push_back(std::move(au));
        } else {
            ShaderUniform su;
            su.name = u.name;
            su.comps = u.comps;
            su.rows = u.rows;
            out.uniforms.push_back(su);
        }
    }
    int slots = 0;
    for (const ShaderUniform &su : out.uniforms) slots += su.rows;
    for (const ShaderArrayUniform &au : out.array_uniforms) slots += au.count;
    if (slots > 16) {
        err = "too many uniform slots (max 16)";
        return false;
    }
    std::string h;
    h += "cbuffer ShaderParams : register(b0) {\n";
    for (int i = 0; i < slots; i++) h += "    float4 shu" + std::to_string(i) + ";\n";
    h += "};\n";
    h += glsl_hlsl_helpers();
    {
        std::map<std::string, std::string> gtv;
        for (const GlslGlobal &g : prog.globals) {
            h += "static const " + glsl_hlsl_type_p(&prog, g.type) + " " + g.name + " = ";
            if (g.expr) glsl_emit_expr(*g.expr, h, &prog, gtv);
            else h += "0";
            h += ";\n";
            gtv[g.name] = g.type;
        }
    }
    for (const GlslFunc &f : prog.funcs) {
        std::map<std::string, std::string> ftv;
        h += glsl_hlsl_type_p(&prog, f.ret_type) + " fb_fn_" + f.name + "(";
        for (size_t pi = 0; pi < f.params.size(); pi++) {
            if (pi) h += ", ";
            h += glsl_hlsl_type_p(&prog, f.params[pi].first) + " " + f.params[pi].second;
            ftv[f.params[pi].second] = f.params[pi].first;
        }
        h += ") {\n";
        for (const auto &st : f.body) glsl_emit_stmt(*st, h, "    ", &prog, ftv);
        h += "}\n";
    }
    h += "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n";
    h += "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n";
    h += "VSOut main(VSIn i) {\n";
    glsl_hlsl_uniform_locals(out, h);
    for (const auto &v : prog.varyings) h += "    float2 " + v.second + " = float2(0.0, 0.0);\n";
    std::map<std::string, std::string> type_vars;
    for (const auto &at : prog.attributes) {
        const std::string &tn = at.first;
        const std::string &nm = at.second;
        if (nm == "a_Position") {
            if (tn == "vec2") h += "    float2 a_Position = i.pos;\n";
            else if (tn == "vec3") h += "    float3 a_Position = float3(i.pos, 0.0);\n";
            else h += "    float4 a_Position = float4(i.pos, 0.0, 1.0);\n";
        } else if (nm == "a_TexCoord" && tn == "vec2") {
            h += "    float2 a_TexCoord = i.uv;\n";
        } else if (nm == "a_Color" && tn == "vec4") {
            h += "    float4 a_Color = i.col;\n";
        } else {
            err = "unsupported vertex attribute " + tn + " " + nm;
            return false;
        }
        type_vars[nm] = tn;
    }
    h += "    float4 gl_Position = float4(i.pos, 0.0, 1.0);\n";
    for (const auto &st : prog.body) glsl_emit_stmt(*st, h, "    ", &prog, type_vars);
    h += "    VSOut o;\n";
    h += "    o.pos = gl_Position;\n";
    if (!prog.varyings.empty()) h += "    o.uv = " + prog.varyings[0].second + ";\n";
    else h += "    o.uv = i.uv;\n";
    h += "    o.col = float4(1.0, 1.0, 1.0, 1.0);\n";
    h += "    return o;\n}\n";
    out.hlsl = h;
    out.prog = std::make_shared<GlslProgram>(std::move(prog));
    out.valid = true;
    fx = std::move(out);
    return true;
}

/* ---- CPU reference evaluator ---- */
struct GlslVal {
    float v[16] = {};
    int n = 1;
    int rows = 1; /* M3.4i: N for matN (n=N columns, rows=N; v[row*N+col] row-major) */
    const GlslStruct *sdef = nullptr; /* M3.4n: struct value when non-null */
    std::vector<GlslVal> fields;
};
static GlslVal glsl_vnum(float x) {
    GlslVal r;
    r.v[0] = x;
    r.n = 1;
    return r;
}
static float glsl_comp(const GlslVal &a, int i) { return a.n == 1 ? a.v[0] : a.v[i < a.n ? i : a.n - 1]; }
static bool glsl_truthy(const GlslVal &a) { return a.v[0] != 0.0f; }
static GlslVal glsl_binary(const GlslVal &a, const GlslVal &b, const std::string &op) {
    if (op == "&&") return glsl_vnum((glsl_truthy(a) && glsl_truthy(b)) ? 1.0f : 0.0f);
    if (op == "||") return glsl_vnum((glsl_truthy(a) || glsl_truthy(b)) ? 1.0f : 0.0f);
    if (op == "==") return glsl_vnum(a.v[0] == b.v[0] ? 1.0f : 0.0f);
    if (op == "!=") return glsl_vnum(a.v[0] != b.v[0] ? 1.0f : 0.0f);
    if (op == "<") return glsl_vnum(a.v[0] < b.v[0] ? 1.0f : 0.0f);
    if (op == ">") return glsl_vnum(a.v[0] > b.v[0] ? 1.0f : 0.0f);
    if (op == "<=") return glsl_vnum(a.v[0] <= b.v[0] ? 1.0f : 0.0f);
    if (op == ">=") return glsl_vnum(a.v[0] >= b.v[0] ? 1.0f : 0.0f);
    GlslVal r;
    if (op == "*" && (a.rows > 1 || b.rows > 1)) {
        /* M3.4i: matN*matN, matN*vecN (column), vecN*matN (row); same algebra as GLSL. */
        if (a.rows > 1 && b.rows > 1) {
            const int ra = a.rows, ca = a.n, cb = b.n;
            if (ca != b.rows) return glsl_vnum(0.0f);
            if (ra * cb > 16) return glsl_vnum(0.0f);
            r.rows = ra;
            r.n = cb;
            for (int i = 0; i < ra; i++)
                for (int j = 0; j < cb; j++) {
                    float sum = 0.0f;
                    for (int k = 0; k < ca; k++) sum += a.v[i * ca + k] * b.v[k * cb + j];
                    r.v[i * cb + j] = sum;
                }
            return r;
        }
        if (a.rows > 1 && b.rows == 1 && b.n == a.n) {
            r.rows = 1;
            r.n = a.rows;
            for (int i = 0; i < a.rows; i++) {
                float sum = 0.0f;
                for (int k = 0; k < a.n; k++) sum += a.v[i * a.n + k] * b.v[k];
                r.v[i] = sum;
            }
            return r;
        }
        if (a.rows == 1 && b.rows > 1 && a.n == b.rows) {
            r.rows = 1;
            r.n = b.n;
            for (int j = 0; j < b.n; j++) {
                float sum = 0.0f;
                for (int k = 0; k < b.rows; k++) sum += a.v[k] * b.v[k * b.n + j];
                r.v[j] = sum;
            }
            return r;
        }
        return glsl_vnum(0.0f);
    }
    r.n = std::max(a.n, b.n);
    for (int i = 0; i < r.n; i++) {
        const float x = glsl_comp(a, i), y = glsl_comp(b, i);
        if (op == "+") r.v[i] = x + y;
        else if (op == "-") r.v[i] = x - y;
        else if (op == "*") r.v[i] = x * y;
        else if (op == "/") r.v[i] = y != 0.0f ? x / y : 0.0f;
        else r.v[i] = 0.0f;
    }
    return r;
}
static GlslVal glsl_swizzle(const GlslVal &a, const std::string &sw, bool &ok) {
    GlslVal r;
    r.n = (int)sw.size();
    ok = r.n >= 1 && r.n <= 4;
    for (size_t i = 0; i < sw.size() && i < 4; i++) {
        int idx = -1;
        switch (sw[i]) {
        case 'x': case 'r': idx = 0; break;
        case 'y': case 'g': idx = 1; break;
        case 'z': case 'b': idx = 2; break;
        case 'w': case 'a': idx = 3; break;
        default: ok = false; idx = 0; break;
        }
        if (idx < 0 || idx >= a.n) ok = false;
        r.v[i] = idx >= 0 && idx < a.n ? a.v[idx] : 0.0f;
    }
    return r;
}
static GlslVal glsl_construct(int n, const std::vector<GlslVal> &args) {
    GlslVal r;
    r.n = n;
    if (args.size() == 1 && args[0].n == 1) {
        for (int i = 0; i < n; i++) r.v[i] = args[0].v[0];
        return r;
    }
    int k = 0;
    for (const GlslVal &a : args)
        for (int i = 0; i < a.n && k < n; i++) r.v[k++] = a.v[i];
    for (int i = k; i < n; i++) r.v[i] = k > 0 ? r.v[k - 1] : 0.0f;
    return r;
}
/* M3.4n: zero-initialised struct value (nested struct fields included). */
static GlslVal glsl_make_default(const GlslStruct &sd, const GlslProgram *prog, int depth) {
    GlslVal v;
    v.sdef = &sd;
    v.fields.resize(sd.fields.size());
    for (size_t i = 0; i < sd.fields.size(); i++) {
        const std::string &ft = sd.fields[i].first;
        const GlslStruct *fsd = prog ? glsl_find_struct(*prog, ft) : nullptr;
        if (fsd && depth < 16) {
            v.fields[i] = glsl_make_default(*fsd, prog, depth + 1);
        } else {
            GlslVal fv;
            const int fm = glsl_mat_dim(ft);
            if (fm > 0) {
                fv.rows = fm;
                fv.n = fm;
            } else {
                fv.n = std::max(1, glsl_type_comps(ft));
            }
            v.fields[i] = fv;
        }
    }
    return v;
}
struct GlslSampler {
    const float *f = nullptr; /* float RGBA source (layer/pass buffer) */
    int fw = 0, fh = 0;
    const uint8_t *u8 = nullptr; /* byte RGBA extra texture */
    int uw = 0, uh = 0;
};
struct GlslEvalEnv {
    std::map<std::string, GlslVal> vars;
    std::map<std::string, std::vector<GlslVal>> arrays; /* M3.4e: local fixed-size arrays */
    std::map<std::string, GlslSampler> samplers;        /* M3.4c: sampler2D name -> bound texture */
    /* M3.4f control flow state. */
    bool brk = false;
    bool cont = false;
    bool discarded = false;
    /* M3.4j user-defined helper functions. */
    const GlslProgram *prog = nullptr;
    int depth = 0;
};
static GlslVal glsl_sample_sampler(const GlslSampler &s, float u, float v) {
    GlslVal r;
    r.n = 4;
    if (s.f && s.fw > 0 && s.fh > 0) {
        const float x = std::clamp(u * (float)s.fw - 0.5f, 0.0f, (float)(s.fw - 1));
        const float y = std::clamp(v * (float)s.fh - 0.5f, 0.0f, (float)(s.fh - 1));
        const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
        const int x1 = std::min(x0 + 1, s.fw - 1), y1 = std::min(y0 + 1, s.fh - 1);
        const float fx = x - (float)x0, fy = y - (float)y0;
        for (int c = 0; c < 4; c++) {
            const float a = s.f[((size_t)y0 * s.fw + x0) * 4 + c] * (1 - fx) +
                            s.f[((size_t)y0 * s.fw + x1) * 4 + c] * fx;
            const float b = s.f[((size_t)y1 * s.fw + x0) * 4 + c] * (1 - fx) +
                            s.f[((size_t)y1 * s.fw + x1) * 4 + c] * fx;
            r.v[c] = a * (1 - fy) + b * fy;
        }
    } else if (s.u8 && s.uw > 0 && s.uh > 0) {
        const float x = std::clamp(u * (float)s.uw - 0.5f, 0.0f, (float)(s.uw - 1));
        const float y = std::clamp(v * (float)s.uh - 0.5f, 0.0f, (float)(s.uh - 1));
        const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
        const int x1 = std::min(x0 + 1, s.uw - 1), y1 = std::min(y0 + 1, s.uh - 1);
        const float fx = x - (float)x0, fy = y - (float)y0;
        for (int c = 0; c < 4; c++) {
            const float a = s.u8[((size_t)y0 * s.uw + x0) * 4 + c] * (1 - fx) +
                            s.u8[((size_t)y0 * s.uw + x1) * 4 + c] * fx;
            const float b = s.u8[((size_t)y1 * s.uw + x0) * 4 + c] * (1 - fx) +
                            s.u8[((size_t)y1 * s.uw + x1) * 4 + c] * fx;
            r.v[c] = (a * (1 - fy) + b * fy) / 255.0f;
        }
    }
    return r;
}
static bool glsl_eval_expr(const GlslExpr &e, GlslEvalEnv &env, GlslVal &out);
static bool glsl_eval_stmts(const std::vector<GlslStmtP> &stmts, GlslEvalEnv &env, bool &returned, GlslVal &ret) {
    for (const auto &sp : stmts) {
        const GlslStmt &st = *sp;
        if (st.kind == GlslStmt::Decl) {
            const int md = glsl_mat_dim(st.type);
            if (md > 0) {
                GlslVal zero;
                zero.rows = md;
                zero.n = md;
                if (st.expr) {
                    if (!glsl_eval_expr(*st.expr, env, zero)) return false;
                }
                env.vars[st.name] = zero;
                continue;
            }
            const int n = glsl_type_comps(st.type);
            if (st.array_size > 0) {
                GlslVal zero;
                zero.n = n > 0 ? n : 1;
                env.arrays[st.name].assign((size_t)st.array_size, zero);
                continue;
            }
            GlslVal v;
            if (st.expr) {
                if (!glsl_eval_expr(*st.expr, env, v)) return false;
            } else if (n < 0 && env.prog) {
                if (const GlslStruct *sd = glsl_find_struct(*env.prog, st.type)) v = glsl_make_default(*sd, env.prog, 0);
            }
            if (n > 0 && v.n != n) {
                v = glsl_construct(n, {v});
            }
            env.vars[st.name] = v;
        } else if (st.kind == GlslStmt::Assign) {
            if (!st.path.empty()) {
                /* M3.4n: struct member assignment (name.field... op expr), by-reference into the root value. */
                auto rit = env.vars.find(st.name);
                if (rit == env.vars.end()) return false;
                GlslVal *cur = &rit->second;
                for (size_t pi = 0; pi + 1 < st.path.size(); pi++) {
                    if (!cur->sdef) return false;
                    const int fi = glsl_field_index(*cur->sdef, st.path[pi]);
                    if (fi < 0 || (size_t)fi >= cur->fields.size()) return false;
                    cur = &cur->fields[(size_t)fi];
                }
                if (!cur->sdef) return false;
                const int fi = glsl_field_index(*cur->sdef, st.path.back());
                if (fi < 0 || (size_t)fi >= cur->fields.size()) return false;
                GlslVal rhs;
                if (!glsl_eval_expr(*st.expr, env, rhs)) return false;
                if (st.op != "=") rhs = glsl_binary(cur->fields[(size_t)fi], rhs, st.op.substr(0, 1));
                cur->fields[(size_t)fi] = rhs;
            } else if (st.index) {
                auto ait = env.arrays.find(st.name);
                if (ait == env.arrays.end()) return false;
                GlslVal iv;
                if (!glsl_eval_expr(*st.index, env, iv)) return false;
                const int idx = (int)std::floor(iv.v[0]);
                if (idx < 0 || idx >= (int)ait->second.size()) return false;
                GlslVal rhs;
                if (!glsl_eval_expr(*st.expr, env, rhs)) return false;
                if (st.op != "=") rhs = glsl_binary(ait->second[(size_t)idx], rhs, st.op.substr(0, 1));
                ait->second[(size_t)idx] = rhs;
            } else {
                GlslVal rhs;
                if (!glsl_eval_expr(*st.expr, env, rhs)) return false;
                if (st.op != "=") {
                    auto it = env.vars.find(st.name);
                    GlslVal old = it == env.vars.end() ? GlslVal() : it->second;
                    rhs = glsl_binary(old, rhs, st.op.substr(0, 1));
                }
                env.vars[st.name] = rhs;
            }
        } else if (st.kind == GlslStmt::For) {
            std::vector<GlslStmtP> one;
            if (st.init) {
                one.assign(1, st.init);
                if (!glsl_eval_stmts(one, env, returned, ret)) return false;
                if (returned) return true;
            }
            int guard = 0;
            while (guard++ < 1024) {
                if (st.expr) {
                    GlslVal c;
                    if (!glsl_eval_expr(*st.expr, env, c)) return false;
                    if (!glsl_truthy(c)) break;
                }
                if (!glsl_eval_stmts(st.a, env, returned, ret)) return false;
                if (returned || env.discarded) return true;
                if (env.brk) {
                    env.brk = false;
                    break;
                }
                if (env.cont) env.cont = false;
                if (st.step) {
                    one.assign(1, st.step);
                    if (!glsl_eval_stmts(one, env, returned, ret)) return false;
                    if (returned) return true;
                }
            }
        } else if (st.kind == GlslStmt::While) {
            int guard = 0;
            while (guard++ < 1024) {
                GlslVal c;
                if (!glsl_eval_expr(*st.expr, env, c)) return false;
                if (!glsl_truthy(c)) break;
                if (!glsl_eval_stmts(st.a, env, returned, ret)) return false;
                if (returned || env.discarded) return true;
                if (env.brk) {
                    env.brk = false;
                    break;
                }
                if (env.cont) env.cont = false;
            }
        } else if (st.kind == GlslStmt::Break) {
            env.brk = true;
            return true;
        } else if (st.kind == GlslStmt::Continue) {
            env.cont = true;
            return true;
        } else if (st.kind == GlslStmt::Discard) {
            env.discarded = true;
            return true;
        } else if (st.kind == GlslStmt::If) {
            GlslVal c;
            if (!glsl_eval_expr(*st.expr, env, c)) return false;
            if (glsl_truthy(c)) {
                if (!glsl_eval_stmts(st.a, env, returned, ret)) return false;
            } else if (!st.b.empty()) {
                if (!glsl_eval_stmts(st.b, env, returned, ret)) return false;
            }
        } else if (st.kind == GlslStmt::Return) {
            if (st.expr) {
                if (!glsl_eval_expr(*st.expr, env, ret)) return false;
            } else {
                auto it = env.vars.find("gl_FragColor");
                ret = it != env.vars.end() ? it->second : GlslVal();
            }
            returned = true;
            return true;
        } else if (st.kind == GlslStmt::Block) {
            if (!glsl_eval_stmts(st.a, env, returned, ret)) return false;
        }
        if (returned) return true;
        if (env.brk || env.cont || env.discarded) return true;
    }
    return true;
}
static bool glsl_eval_expr(const GlslExpr &e, GlslEvalEnv &env, GlslVal &out) {
    switch (e.kind) {
    case GlslExpr::Num: out = glsl_vnum((float)e.num); return true;
    case GlslExpr::Ident: {
        auto it = env.vars.find(e.s);
        if (it == env.vars.end()) return false;
        out = it->second;
        return true;
    }
    case GlslExpr::Member: {
        GlslVal b;
        if (!glsl_eval_expr(*e.args[0], env, b)) return false;
        if (b.sdef) {
            /* M3.4n: struct field read. */
            const int fi = glsl_field_index(*b.sdef, e.s);
            if (fi < 0 || (size_t)fi >= b.fields.size()) return false;
            out = b.fields[(size_t)fi];
            return true;
        }
        bool ok = false;
        out = glsl_swizzle(b, e.s, ok);
        return ok;
    }
    case GlslExpr::Index: {
        if (e.args.size() < 2) return false;
        if (e.args[0]->kind == GlslExpr::Ident) {
            auto mit = env.vars.find(e.args[0]->s);
            if (mit != env.vars.end() && mit->second.rows > 1) {
                GlslVal iv;
                if (!glsl_eval_expr(*e.args[1], env, iv)) return false;
                const int idx = (int)std::floor(iv.v[0]);
                const int cols = mit->second.n;
                const int rows = mit->second.rows;
                if (idx < 0 || idx >= cols) return false;
                out.rows = 1;
                out.n = rows;
                for (int r = 0; r < rows && r < 4; r++) out.v[r] = mit->second.v[r * cols + idx];
                return true;
            }
        }
        if (e.args[0]->kind != GlslExpr::Ident) return false;
        auto it = env.arrays.find(e.args[0]->s);
        if (it == env.arrays.end()) return false;
        GlslVal iv;
        if (!glsl_eval_expr(*e.args[1], env, iv)) return false;
        const int idx = (int)std::floor(iv.v[0]);
        if (idx < 0 || idx >= (int)it->second.size()) return false;
        out = it->second[(size_t)idx];
        return true;
    }
    case GlslExpr::IncDec: {
        if (e.args.empty() || e.args[0]->kind != GlslExpr::Ident) return false;
        const std::string &nm = e.args[0]->s;
        auto it = env.vars.find(nm);
        GlslVal old = it == env.vars.end() ? GlslVal() : it->second;
        const float delta = (e.s.size() >= 2 && e.s.compare(e.s.size() - 2, 2, "--") == 0) ? -1.0f : 1.0f;
        GlslVal nv = old;
        nv.v[0] = old.v[0] + delta;
        env.vars[nm] = nv;
        out = e.s.rfind("pre", 0) == 0 ? nv : old;
        return true;
    }
    case GlslExpr::Unary: {
        GlslVal a;
        if (!glsl_eval_expr(*e.args[0], env, a)) return false;
        if (e.s == "!") {
            out = glsl_vnum(glsl_truthy(a) ? 0.0f : 1.0f);
        } else {
            out = a;
            for (int i = 0; i < out.n * out.rows && i < 16; i++) out.v[i] = -out.v[i];
        }
        return true;
    }
    case GlslExpr::Binary: {
        GlslVal a, b;
        if (!glsl_eval_expr(*e.args[0], env, a) || !glsl_eval_expr(*e.args[1], env, b)) return false;
        out = glsl_binary(a, b, e.s);
        return true;
    }
    case GlslExpr::Ternary: {
        GlslVal c, a, b;
        if (!glsl_eval_expr(*e.args[0], env, c)) return false;
        if (glsl_truthy(c)) {
            if (!glsl_eval_expr(*e.args[1], env, a)) return false;
            out = a;
        } else {
            if (!glsl_eval_expr(*e.args[2], env, b)) return false;
            out = b;
        }
        return true;
    }
    case GlslExpr::Call: {
        if ((e.s == "float" || e.s == "int") && e.args.size() == 1) {
            GlslVal a;
            if (!glsl_eval_expr(*e.args[0], env, a)) return false;
            const float x = glsl_comp(a, 0);
            out = glsl_vnum(e.s == "int" ? (float)(int)x : x);
            return true;
        }
        {
            const int md = glsl_mat_dim(e.s);
            if (md) {
                /* M3.4i: matN(1 scalar)=diagonal, matN(N vecN)=columns, matN(N*N scalars)=column-major. */
                std::vector<GlslVal> a;
                for (const auto &arg : e.args) {
                    GlslVal v;
                    if (!glsl_eval_expr(*arg, env, v)) return false;
                    a.push_back(v);
                }
                out = GlslVal();
                out.rows = md;
                out.n = md;
                if (a.size() == 1 && a[0].rows == 1 && a[0].n == 1) {
                    for (int i = 0; i < md; i++) out.v[i * md + i] = a[0].v[0];
                    return true;
                }
                if ((int)a.size() == md) {
                    bool ok = true;
                    for (int c = 0; c < md && ok; c++) {
                        if (a[(size_t)c].rows != 1 || a[(size_t)c].n != md) {
                            ok = false;
                            break;
                        }
                        for (int r = 0; r < md; r++) out.v[r * md + c] = a[(size_t)c].v[r];
                    }
                    if (ok) return true;
                }
                if ((int)a.size() == md * md) {
                    for (int k = 0; k < md * md; k++) out.v[(k % md) * md + (k / md)] = glsl_comp(a[(size_t)k], 0);
                    return true;
                }
                return false;
            }
        }
        if (e.s == "vec2" || e.s == "vec3" || e.s == "vec4") {
            std::vector<GlslVal> args;
            for (const auto &a : e.args) {
                GlslVal v;
                if (!glsl_eval_expr(*a, env, v)) return false;
                args.push_back(v);
            }
            out = glsl_construct(e.s == "vec2" ? 2 : e.s == "vec3" ? 3 : 4, args);
            return true;
        }
        if (env.prog) {
            /* M3.4n: struct constructor: StructName(field0, field1, ...). */
            if (const GlslStruct *sd = glsl_find_struct(*env.prog, e.s)) {
                if (e.args.size() != sd->fields.size()) return false;
                out = glsl_make_default(*sd, env.prog, 0);
                for (size_t i = 0; i < sd->fields.size(); i++) {
                    GlslVal av;
                    if (!glsl_eval_expr(*e.args[i], env, av)) return false;
                    const std::string &ft = sd->fields[i].first;
                    const int fm = glsl_mat_dim(ft);
                    const int fn = glsl_type_comps(ft);
                    if (fm > 0) {
                        if (av.rows != fm) return false;
                    } else if (fn > 0 && av.rows == 1 && av.n != fn) {
                        av = glsl_construct(fn, {av});
                    }
                    out.fields[i] = av;
                }
                return true;
            }
        }
        if (e.s == "texture2D") {
            if (e.args.size() < 2) return false;
            GlslVal uv;
            if (!glsl_eval_expr(*e.args[1], env, uv)) return false;
            const std::string sname = e.args[0]->kind == GlslExpr::Ident ? e.args[0]->s : std::string();
            auto sit = env.samplers.find(sname);
            if (sit == env.samplers.end()) {
                out = GlslVal();
                out.n = 4;
                return true;
            }
            out = glsl_sample_sampler(sit->second, uv.v[0], uv.n > 1 ? uv.v[1] : 0.0f);
            return true;
        }
        std::vector<GlslVal> a;
        for (const auto &arg : e.args) {
            GlslVal v;
            if (!glsl_eval_expr(*arg, env, v)) return false;
            a.push_back(v);
        }
        auto unary = [&](float (*fn)(float)) -> bool {
            if (a.empty()) return false;
            out = a[0];
            for (int i = 0; i < out.n; i++) out.v[i] = fn(out.v[i]);
            return true;
        };
        if (e.s == "abs") return unary([](float x) { return std::fabs(x); });
        if (e.s == "floor") return unary([](float x) { return std::floor(x); });
        if (e.s == "fract") return unary([](float x) { return x - std::floor(x); });
        if (e.s == "sin") return unary([](float x) { return std::sin(x); });
        if (e.s == "cos") return unary([](float x) { return std::cos(x); });
        if (e.s == "sqrt") return unary([](float x) { return x > 0.0f ? std::sqrt(x) : 0.0f; });
        if (e.s == "exp") return unary([](float x) { return std::exp(x); });
        if (e.s == "exp2") return unary([](float x) { return std::exp2(x); });
        if (e.s == "log") return unary([](float x) { return std::log(x); });
        if (e.s == "log2") return unary([](float x) { return std::log2(x); });
        if (e.s == "tan") return unary([](float x) { return std::tan(x); });
        if (e.s == "asin") return unary([](float x) { return std::asin(x); });
        if (e.s == "acos") return unary([](float x) { return std::acos(x); });
        if (e.s == "sign")
            return unary([](float x) { return x > 0.0f ? 1.0f : (x < 0.0f ? -1.0f : 0.0f); });
        if (e.s == "round") return unary([](float x) { return std::round(x); });
        if (e.s == "atan") {
            if (a.size() >= 2) {
                out.n = std::max(a[0].n, a[1].n);
                for (int i = 0; i < out.n; i++) out.v[i] = std::atan2(glsl_comp(a[0], i), glsl_comp(a[1], i));
                return true;
            }
            return unary([](float x) { return std::atan(x); });
        }
        if (e.s == "mod" && a.size() >= 2) {
            out.n = std::max(a[0].n, a[1].n);
            for (int i = 0; i < out.n; i++) {
                const float x = glsl_comp(a[0], i), y = glsl_comp(a[1], i);
                out.v[i] = x - y * std::floor(x / y);
            }
            return true;
        }
        if (e.s == "normalize" && a.size() >= 1) {
            float s = 0.0f;
            for (int i = 0; i < a[0].n; i++) s += a[0].v[i] * a[0].v[i];
            const float len = std::sqrt(s);
            out = a[0];
            if (len > 1e-12f)
                for (int i = 0; i < out.n; i++) out.v[i] /= len;
            return true;
        }
        if (e.s == "distance" && a.size() >= 2) {
            const int n = std::max(a[0].n, a[1].n);
            float s = 0.0f;
            for (int i = 0; i < n; i++) {
                const float d = glsl_comp(a[0], i) - glsl_comp(a[1], i);
                s += d * d;
            }
            out = glsl_vnum(std::sqrt(s));
            return true;
        }
        if (e.s == "reflect" && a.size() >= 2) {
            const int n = a[0].n;
            float dp = 0.0f;
            for (int i = 0; i < n; i++) dp += glsl_comp(a[1], i) * glsl_comp(a[0], i);
            out.n = n;
            for (int i = 0; i < n; i++) out.v[i] = glsl_comp(a[0], i) - 2.0f * dp * glsl_comp(a[1], i);
            return true;
        }
        if (e.s == "length" && a.size() >= 1) {
            float s = 0.0f;
            for (int i = 0; i < a[0].n; i++) s += a[0].v[i] * a[0].v[i];
            out = glsl_vnum(std::sqrt(s));
            return true;
        }
        if (e.s == "dot" && a.size() >= 2) {
            const int n = std::min(a[0].n, a[1].n);
            float s = 0.0f;
            for (int i = 0; i < n; i++) s += a[0].v[i] * a[1].v[i];
            out = glsl_vnum(s);
            return true;
        }
        if (e.s == "mix" && a.size() >= 3) {
            out.n = std::max(a[0].n, std::max(a[1].n, a[2].n));
            for (int i = 0; i < out.n; i++) {
                const float x = glsl_comp(a[0], i), y = glsl_comp(a[1], i), t = glsl_comp(a[2], i);
                out.v[i] = x + (y - x) * t;
            }
            return true;
        }
        if (e.s == "clamp" && a.size() >= 3) {
            out.n = std::max(a[0].n, std::max(a[1].n, a[2].n));
            for (int i = 0; i < out.n; i++)
                out.v[i] = std::clamp(glsl_comp(a[0], i), glsl_comp(a[1], i), glsl_comp(a[2], i));
            return true;
        }
        if ((e.s == "min" || e.s == "max") && a.size() >= 2) {
            out.n = std::max(a[0].n, a[1].n);
            for (int i = 0; i < out.n; i++) {
                const float x = glsl_comp(a[0], i), y = glsl_comp(a[1], i);
                out.v[i] = e.s == "min" ? std::min(x, y) : std::max(x, y);
            }
            return true;
        }
        if ((e.s == "pow" || e.s == "step" || e.s == "smoothstep") && e.args.size() >= 1) {
            if (e.s == "pow" && a.size() >= 2) {
                out.n = std::max(a[0].n, a[1].n);
                for (int i = 0; i < out.n; i++) out.v[i] = std::pow(glsl_comp(a[0], i), glsl_comp(a[1], i));
                return true;
            }
            if (e.s == "step" && a.size() >= 2) {
                out.n = std::max(a[0].n, a[1].n);
                for (int i = 0; i < out.n; i++) out.v[i] = glsl_comp(a[1], i) < glsl_comp(a[0], i) ? 0.0f : 1.0f;
                return true;
            }
            if (e.s == "smoothstep" && a.size() >= 3) {
                out.n = std::max(a[0].n, std::max(a[1].n, a[2].n));
                for (int i = 0; i < out.n; i++) {
                    const float x = glsl_comp(a[0], i), y = glsl_comp(a[1], i), z = glsl_comp(a[2], i);
                    float t;
                    if (std::fabs(y - x) < 1e-8f) t = z >= y ? 1.0f : 0.0f;
                    else t = std::clamp((z - x) / (y - x), 0.0f, 1.0f);
                    out.v[i] = t * t * (3.0f - 2.0f * t);
                }
                return true;
            }
        }
        if (env.prog) {
            for (const GlslFunc &f : env.prog->funcs) {
                if (f.name != e.s) continue;
                if (f.params.size() != e.args.size()) return false;
                if (env.depth >= 32) return false;
                std::vector<GlslVal> av;
                for (const auto &arg : e.args) {
                    GlslVal v;
                    if (!glsl_eval_expr(*arg, env, v)) return false;
                    av.push_back(v);
                }
                GlslEvalEnv sub = env;
                sub.depth = env.depth + 1;
                sub.brk = sub.cont = sub.discarded = false;
                for (size_t i = 0; i < f.params.size(); i++) {
                    const std::string &ptype = f.params[i].first;
                    GlslVal pv = av[i];
                    const int md = glsl_mat_dim(ptype);
                    if (md > 0) {
                        if (pv.rows != md) return false;
                    } else {
                        const int n = glsl_type_comps(ptype);
                        if (n > 0 && pv.rows == 1 && pv.n != n) pv = glsl_construct(n, {pv});
                    }
                    sub.vars[f.params[i].second] = pv;
                }
                bool fret = false;
                GlslVal fval;
                if (!glsl_eval_stmts(f.body, sub, fret, fval)) return false;
                if (sub.discarded) env.discarded = true;
                out = fret ? fval : GlslVal();
                return true;
            }
        }
        return false;
    }
    }
    return false;
}

/* Applies the CPU reference evaluator pixel-by-pixel (UV = pixel centre, clamp-to-edge bilinear
 * source sampling, RGBA output clamped to [0,1] like the UNORM GPU target). */
/* M3.4l: CPU evaluation of a vertex stage on the fullscreen quad. The quad is parameterised
 * by (u,v) in [0,1]^2: input a_Position = (2u-1, 1-2v), a_TexCoord = (u,v). The VS output must
 * be affine in (u,v) (typical 2D pass: identity/flip/scale/offset of the quad and UVs); the
 * affine map gives the interpolated varying (TEXCOORD0) for every output pixel. */
struct FbVsQuad {
    bool valid = false;
    bool affine = false;
    float p00x = 0, p00y = 0, dux = 1, duy = 0, dvx = 0, dvy = -1; /* NDC position */
    float t00x = 0, t00y = 0, tux = 1, tuy = 0, tvx = 0, tvy = 1; /* first varying */
};
static bool fb_vs_eval_corner(const ShaderFx &vfx, double u, double v, float &px, float &py, float &tx,
                              float &ty) {
    if (!vfx.valid || !vfx.prog) return false;
    GlslEvalEnv venv;
    venv.prog = vfx.prog.get();
    for (const ShaderUniform &un : vfx.uniforms) {
        GlslVal val;
        if (un.rows > 1) {
            val.rows = un.rows;
            val.n = un.comps;
            const int words = std::min(16, un.rows * un.comps);
            for (int k = 0; k < words; k++) val.v[k] = un.val[k];
        } else {
            val.n = std::max(1, std::min(4, un.comps));
            for (int c = 0; c < 4; c++) val.v[c] = un.val[c];
        }
        venv.vars[un.name] = val;
    }
    {
        GlslEvalEnv genv = venv;
        for (const GlslGlobal &g : vfx.prog->globals) {
            const int gm = glsl_mat_dim(g.type);
            const int gn = gm > 0 ? gm : glsl_type_comps(g.type);
            GlslVal gv;
            if (gm > 0) {
                gv.rows = gm;
                gv.n = gm;
            } else {
                gv.n = gn > 0 ? gn : 1;
            }
            if (g.expr && !glsl_eval_expr(*g.expr, genv, gv)) continue;
            if (gm == 0 && gn > 0 && gv.rows == 1 && gv.n != gn) gv = glsl_construct(gn, {gv});
            genv.vars[g.name] = gv;
            venv.vars[g.name] = gv;
        }
    }
    for (const auto &at : vfx.prog->attributes) {
        const std::string &tn = at.first;
        const std::string &nm = at.second;
        if (nm == "a_Position") {
            GlslVal pv;
            pv.n = tn == "vec2" ? 2 : tn == "vec3" ? 3 : 4;
            pv.v[0] = (float)(2.0 * u - 1.0);
            pv.v[1] = (float)(1.0 - 2.0 * v);
            pv.v[2] = 0.0f;
            pv.v[3] = 1.0f;
            venv.vars[nm] = pv;
        } else if (nm == "a_TexCoord" && tn == "vec2") {
            GlslVal tv;
            tv.n = 2;
            tv.v[0] = (float)u;
            tv.v[1] = (float)v;
            venv.vars[nm] = tv;
        } else if (nm == "a_Color" && tn == "vec4") {
            GlslVal cv;
            cv.n = 4;
            cv.v[0] = cv.v[1] = cv.v[2] = cv.v[3] = 1.0f;
            venv.vars[nm] = cv;
        } else {
            return false;
        }
    }
    GlslVal gp;
    gp.n = 4;
    gp.v[0] = (float)(2.0 * u - 1.0);
    gp.v[1] = (float)(1.0 - 2.0 * v);
    gp.v[2] = 0.0f;
    gp.v[3] = 1.0f;
    venv.vars["gl_Position"] = gp;
    bool returned = false;
    GlslVal ret;
    if (!glsl_eval_stmts(vfx.prog->body, venv, returned, ret)) return false;
    const GlslVal &pos = venv.vars["gl_Position"];
    px = pos.v[0];
    py = pos.v[1];
    if (!vfx.prog->varyings.empty()) {
        auto vit = venv.vars.find(vfx.prog->varyings[0].second);
        if (vit == venv.vars.end() || vit->second.n < 2) return false;
        tx = vit->second.v[0];
        ty = vit->second.v[1];
    } else {
        tx = (float)u;
        ty = (float)v;
    }
    return true;
}
static FbVsQuad fb_vs_quad(const ShaderFx &vfx) {
    FbVsQuad q;
    if (!vfx.is_vertex || !vfx.valid || !vfx.prog) return q;
    float px[4], py[4], tx[4], ty[4];
    const double us[4] = {0.0, 1.0, 0.0, 1.0};
    const double vs[4] = {0.0, 0.0, 1.0, 1.0};
    for (int k = 0; k < 4; k++)
        if (!fb_vs_eval_corner(vfx, us[k], vs[k], px[k], py[k], tx[k], ty[k])) return q;
    q.valid = true;
    q.p00x = px[0];
    q.p00y = py[0];
    q.dux = px[1] - px[0];
    q.duy = py[1] - py[0];
    q.dvx = px[2] - px[0];
    q.dvy = py[2] - py[0];
    q.t00x = tx[0];
    q.t00y = ty[0];
    q.tux = tx[1] - tx[0];
    q.tuy = ty[1] - ty[0];
    q.tvx = tx[2] - tx[0];
    q.tvy = ty[2] - ty[0];
    q.affine = std::fabs((px[3] - px[0]) - (q.dux + q.dvx)) < 1e-4 &&
               std::fabs((py[3] - py[0]) - (q.duy + q.dvy)) < 1e-4 &&
               std::fabs((tx[3] - tx[0]) - (q.tux + q.tvx)) < 1e-4 &&
               std::fabs((ty[3] - ty[0]) - (q.tuy + q.tvy)) < 1e-4;
    return q;
}

static void fb_shaderfx_apply_cpu(const float *src, float *dst, int w, int h, const ShaderFx &fx,
                                  const std::vector<ShaderUniform> *uniform_values = nullptr) {
    if (!fx.valid || !fx.prog || w <= 0 || h <= 0) {
        memcpy(dst, src, (size_t)w * (size_t)h * 4 * sizeof(float));
        return;
    }
    const std::vector<ShaderUniform> &uvals = uniform_values ? *uniform_values : fx.uniforms;
    GlslEvalEnv env;
    env.prog = fx.prog.get();
    for (const ShaderArrayUniform &au : fx.array_uniforms) {
        std::vector<GlslVal> arr((size_t)au.count);
        for (int e = 0; e < au.count; e++) {
            GlslVal v;
            v.n = std::max(1, std::min(4, au.comps));
            for (int c = 0; c < 4; c++) v.v[c] = au.data[(size_t)e * 4 + (size_t)c];
            arr[(size_t)e] = v;
        }
        env.arrays[au.name] = std::move(arr);
    }
    {
        GlslSampler primary;
        primary.f = src;
        primary.fw = w;
        primary.fh = h;
        if (fx.prog && !fx.prog->samplers.empty()) env.samplers[fx.prog->samplers[0]] = primary;
        for (const ShaderExtraTex &et : fx.extra_tex) {
            if (!et.tex) continue;
            GlslSampler es;
            es.u8 = et.tex->image_rgba(0);
            es.uw = et.tex->image_w(0);
            es.uh = et.tex->image_h(0);
            if (es.u8 && es.uw > 0 && es.uh > 0) env.samplers[et.sampler] = es;
        }
    }
    /* M3.4k: evaluate file-scope const declarations once (in order; may call builtins/user funcs). */
    std::map<std::string, GlslVal> global_vals;
    if (fx.prog && !fx.prog->globals.empty()) {
        GlslEvalEnv genv = env;
        for (const GlslGlobal &g : fx.prog->globals) {
            const int gm = glsl_mat_dim(g.type);
            const int gn = gm > 0 ? gm : glsl_type_comps(g.type);
            GlslVal gv;
            if (gm > 0) {
                gv.rows = gm;
                gv.n = gm;
            } else {
                gv.n = gn > 0 ? gn : 1;
            }
            if (g.expr && !glsl_eval_expr(*g.expr, genv, gv)) continue;
            if (gm == 0 && gn > 0 && gv.rows == 1 && gv.n != gn) gv = glsl_construct(gn, {gv});
            genv.vars[g.name] = gv;
            global_vals[g.name] = gv;
        }
    }
    /* M3.4l: optional vertex stage; require an affine quad map so pixels can be inverted. */
    FbVsQuad vsq;
    bool has_vs = false;
    if (fx.vertex && fx.vertex->valid) {
        vsq = fb_vs_quad(*fx.vertex);
        if (!vsq.valid || !vsq.affine) {
            memcpy(dst, src, (size_t)w * (size_t)h * 4 * sizeof(float));
            return;
        }
        has_vs = true;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            env.vars.clear();
            env.brk = env.cont = env.discarded = false;
            for (size_t ui = 0; ui < uvals.size(); ui++) {
                const ShaderUniform &u = uvals[ui];
                GlslVal v;
                if (u.rows > 1) {
                    /* M3.4i: matrix uniform (val = row-major N*N). */
                    v.rows = u.rows;
                    v.n = u.comps;
                    const int words = std::min(16, u.rows * u.comps);
                    for (int k = 0; k < words; k++) v.v[k] = u.val[k];
                } else {
                    v.n = std::max(1, std::min(4, u.comps));
                    for (int c = 0; c < 4; c++) v.v[c] = u.val[c];
                }
                env.vars[u.name] = v;
            }
            for (const auto &gv : global_vals) env.vars[gv.first] = gv.second;
            float pu = ((float)x + 0.5f) / (float)w, pv = ((float)y + 0.5f) / (float)h;
            if (has_vs) {
                const float nx = pu * 2.0f - 1.0f, ny = 1.0f - pv * 2.0f;
                const float dx = nx - vsq.p00x, dy = ny - vsq.p00y;
                const float det = vsq.dux * vsq.dvy - vsq.dvx * vsq.duy;
                if (std::fabs(det) < 1e-12f) {
                    float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
                    d[0] = d[1] = d[2] = d[3] = 0.0f;
                    continue;
                }
                const float qu = (dx * vsq.dvy - dy * vsq.dvx) / det;
                const float qv = (vsq.dux * dy - vsq.duy * dx) / det;
                if (qu < 0.0f || qu > 1.0f || qv < 0.0f || qv > 1.0f) {
                    /* outside the transformed quad: GPU leaves the cleared target transparent */
                    float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
                    d[0] = d[1] = d[2] = d[3] = 0.0f;
                    continue;
                }
                pu = vsq.t00x + qu * vsq.tux + qv * vsq.tvx;
                pv = vsq.t00y + qu * vsq.tuy + qv * vsq.tvy;
            }
            for (const auto &vr : fx.prog->varyings) {
                GlslVal uv;
                uv.n = 2;
                uv.v[0] = pu;
                uv.v[1] = pv;
                env.vars[vr.second] = uv;
            }
            GlslVal frag;
            frag.n = 4;
            frag.v[0] = (float)x + 0.5f;
            frag.v[1] = (float)y + 0.5f;
            frag.v[2] = 0.0f;
            frag.v[3] = 1.0f;
            env.vars["gl_FragCoord"] = frag;
            GlslVal outval;
            outval.n = 4;
            env.vars["gl_FragColor"] = outval;
            bool returned = false;
            GlslVal ret;
            if (!glsl_eval_stmts(fx.prog->body, env, returned, ret)) {
                /* unsupported construct at runtime: leave the source pixel unchanged */
                for (int c = 0; c < 4; c++) dst[((size_t)y * (size_t)w + (size_t)x) * 4 + c] = src[((size_t)y * (size_t)w + (size_t)x) * 4 + c];
                continue;
            }
            if (env.discarded) {
                /* discard: the GPU pass target is cleared before drawing, so the pixel is zero. */
                float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
                d[0] = d[1] = d[2] = d[3] = 0.0f;
                continue;
            }
            if (!returned && env.vars.count("gl_FragColor")) outval = env.vars["gl_FragColor"];
            float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
            /* Custom post-effect output is treated as premultiplied RGBA (the layer texture fed
             * to the shader is premultiplied and the GPU composite path keeps ONE/INV_SRC_ALPHA
             * semantics), so clamp + premultiply here to mirror the GPU targets. */
            const float oa = std::clamp(glsl_comp(outval, 3), 0.0f, 1.0f);
            for (int c = 0; c < 3; c++) d[c] = std::clamp(glsl_comp(outval, c), 0.0f, 1.0f) * oa;
            d[3] = oa;
        }
    }
}

static int fb_detect_effect_kind(const std::string &file, const Vfs &vfs) {
    int k = fb_effect_kind_token(file);
    if (k >= 0) return k;
    Json def;
    if (!fb_load_json_vfs(vfs, file, def)) return -1;
    std::string nm;
    if (def.get("name") && fb_json_str(def.get("name"), nm)) {
        k = fb_effect_kind_token(nm);
        if (k >= 0) return k;
    }
    const Json *passes = def.get("passes");
    if (passes && passes->type == Json::Arr) {
        for (const Json &p : passes->a) {
            if (p.type != Json::Obj) continue;
            std::string mat;
            if (p.get("material") && fb_json_str(p.get("material"), mat)) {
                k = fb_effect_kind_token(mat);
                if (k >= 0) return k;
            }
            if (const Json *mats = p.get("materials"); mats && mats->type == Json::Arr) {
                for (const Json &m : mats->a)
                    if (fb_json_str(&m, mat)) {
                        k = fb_effect_kind_token(mat);
                        if (k >= 0) return k;
                    }
            }
            std::string sh;
            if (p.get("shader") && fb_json_str(p.get("shader"), sh) && !sh.empty()) {
                std::string ls;
                for (char ch : sh) ls.push_back((char)std::tolower((unsigned char)ch));
                if ((ls.size() >= 5 && ls.compare(ls.size() - 5, 5, ".frag") == 0) ||
                    (ls.size() >= 5 && ls.compare(ls.size() - 5, 5, ".glsl") == 0))
                    return (int)EffectKind::CustomShader;
            }
        }
    }
    return -1;
}

/* M3.4l: load shader uniform values (scalars/vectors/matrix uniforms + array uniforms) from
 * the pass constantshadervalues in the scene instance (inst_passes) or effect file
 * (def_passes). allow_bindings enables timeline/SceneScript bindings on scalar/vector uniforms. */
static void fb_load_shader_uniforms(ShaderFx &fx, const Json *inst_passes, const Json *def_passes,
                                    const std::string &label, Diag &diag, bool allow_bindings,
                                    const Vfs *vfs = nullptr) {
    for (ShaderUniform &u : fx.uniforms) {
        const std::string alt = "ui_editor_properties_" + u.name;
        const char *keys[2] = {u.name.c_str(), alt.c_str()};
        if (u.rows > 1) {
            /* M3.4i: matrix uniform values from constantshadervalues: flat column-major
             * array of N*N numbers (GLSL constructor order) or N column arrays. */
            const Json *raw = nullptr;
            for (int pass_sel = 0; pass_sel < 2 && !raw; pass_sel++) {
                const Json *ps = pass_sel == 0 ? inst_passes : def_passes;
                for (int ki = 0; ki < 2 && !raw; ki++) raw = fb_passes_const_raw(ps, keys[ki]);
            }
            const Json *d = raw ? fb_dyn_value(raw) : nullptr;
            const int N = u.rows;
            if (d && d->type == Json::Arr && (int)d->a.size() == N * N) {
                for (int k = 0; k < N * N; k++) {
                    double s = 0.0;
                    if (fb_json_num(&d->a[(size_t)k], s)) u.val[(k % N) * N + (k / N)] = (float)s;
                }
            } else if (d && d->type == Json::Arr && (int)d->a.size() == N) {
                for (int c = 0; c < N; c++) {
                    const Json *col = &d->a[(size_t)c];
                    if (col->type != Json::Arr || (int)col->a.size() != N) continue;
                    for (int r = 0; r < N; r++) {
                        double s = 0.0;
                        if (fb_json_num(&col->a[(size_t)r], s)) u.val[r * N + c] = (float)s;
                    }
                }
            }
            continue;
        }
        bool got = false;
        for (int pass_sel = 0; pass_sel < 2 && !got; pass_sel++) {
            const Json *ps = pass_sel == 0 ? inst_passes : def_passes;
            for (int ki = 0; ki < 2 && !got; ki++) {
                double v[4] = {0.0, 0.0, 0.0, 0.0};
                if (fb_passes_const_vec(ps, keys[ki], v, u.comps)) {
                    for (int k = 0; k < u.comps && k < 4; k++) u.val[k] = (float)v[k];
                    got = true;
                } else {
                    double s = 0.0;
                    if (u.comps == 1 && fb_passes_const_num(ps, keys[ki], s)) {
                        u.val[0] = (float)s;
                        got = true;
                    }
                }
            }
        }
        if (!allow_bindings) continue;
        /* M3.4b: optional timeline / SceneScript binding on the uniform constant. */
        const Json *raw = nullptr;
        for (int pass_sel = 0; pass_sel < 2 && !raw; pass_sel++) {
            const Json *ps = pass_sel == 0 ? inst_passes : def_passes;
            for (int ki = 0; ki < 2 && !raw; ki++) raw = fb_passes_const_raw(ps, keys[ki]);
        }
        if (const Json *anim = fb_prop_animation(raw)) {
            Timeline tl;
            if (fb_parse_timeline(anim, label, u.name.c_str(), tl, diag)) u.anim = std::move(tl);
        }
        if (fb_prop_script_src(raw))
            (void)fb_compile_script(raw, label, u.name.c_str(), u.script, diag, vfs);
    }
    /* M3.4g: constant array uniforms from constantshadervalues (JSON array). */
    for (ShaderArrayUniform &au : fx.array_uniforms) {
        const std::string alt = "ui_editor_properties_" + au.name;
        const char *keys[2] = {au.name.c_str(), alt.c_str()};
        const Json *raw = nullptr;
        for (int pass_sel = 0; pass_sel < 2 && !raw; pass_sel++) {
            const Json *ps = pass_sel == 0 ? inst_passes : def_passes;
            for (int ki = 0; ki < 2 && !raw; ki++) raw = fb_passes_const_raw(ps, keys[ki]);
        }
        const Json *d = raw ? fb_dyn_value(raw) : nullptr;
        if (!d || d->type != Json::Arr) continue;
        for (int e = 0; e < au.count && e < (int)d->a.size(); e++) {
            double t[4] = {0.0, 0.0, 0.0, 0.0};
            int got = fb_json_vec(&d->a[e], t, au.comps);
            if (got <= 0) {
                double s = 0.0;
                if (fb_json_num(&d->a[e], s)) {
                    got = 1;
                    t[0] = s;
                }
            }
            for (int k = 0; k < au.comps && k < 4 && k < got; k++)
                au.data[(size_t)e * 4 + (size_t)k] = (float)t[k];
        }
    }
}

static void fb_parse_layer_effects(const Json *fx, const Vfs &vfs, TexCache &texcache, const std::string &label,
                                   Layer &L, std::vector<std::string> &unsupported, int &unsupported_n, Diag &diag) {
    if (!fx || fx->type != Json::Arr) return;
    for (const Json &ef : fx->a) {
        if (ef.type != Json::Obj) {
            unsupported_n++;
            continue;
        }
        bool visible = true;
        if (ef.get("visible")) {
            bool vb = true;
            if (fb_json_bool(ef.get("visible"), vb)) visible = vb;
        }
        if (!visible) continue;
        std::string file;
        if (ef.get("file")) fb_json_str(ef.get("file"), file);
        int kind = file.empty() ? -1 : fb_detect_effect_kind(file, vfs);
        if (kind < 0) {
            std::string name = file.empty() ? "(no file)" : file;
            size_t slash = name.find_last_of('/');
            if (slash != std::string::npos) name = name.substr(slash + 1);
            if (name == "effect.json" && file.size() >= 8) {
                std::string dir = file.substr(0, file.size() - 12);
                size_t s2 = dir.find_last_of('/');
                name = s2 != std::string::npos ? dir.substr(s2 + 1) : dir;
            }
            if (std::find(unsupported.begin(), unsupported.end(), name) == unsupported.end()) unsupported.push_back(name);
            unsupported_n++;
            continue;
        }
        const Json *inst_passes = ef.get("passes");
        Json def;
        const Json *def_passes = nullptr;
        if (!file.empty() && fb_load_json_vfs(vfs, file, def)) def_passes = def.get("passes");
        auto get_num = [&](const char *key, double fallback) {
            double v = 0.0;
            if (fb_passes_const_num(inst_passes, key, v)) return v;
            if (fb_passes_const_num(def_passes, key, v)) return v;
            return fallback;
        };
        auto get_vec = [&](const char *key, double *out, int n) {
            if (fb_passes_const_vec(inst_passes, key, out, n)) return true;
            if (fb_passes_const_vec(def_passes, key, out, n)) return true;
            return false;
        };
        auto parse_fx_anim = [&](const char *key, const char *prop, Timeline &slot) {
            const Json *raw = fb_passes_const_raw(inst_passes, key);
            if (!raw) raw = fb_passes_const_raw(def_passes, key);
            const Json *anim = fb_prop_animation(raw);
            if (!anim) return;
            Timeline tl;
            if (fb_parse_timeline(anim, label, prop, tl, diag)) slot = std::move(tl);
        };
        auto parse_fx_script = [&](const char *key, const char *prop, PropScript &slot) {
            const Json *raw = fb_passes_const_raw(inst_passes, key);
            if (!raw) raw = fb_passes_const_raw(def_passes, key);
            if (!fb_prop_script_src(raw)) return;
            (void)fb_compile_script(raw, label, prop, slot, diag, &vfs);
        };
        LayerEffect le;
        le.kind = (EffectKind)kind;
        switch (le.kind) {
        case EffectKind::Tint: {
            double c[3] = {1.0, 1.0, 1.0};
            get_vec("ui_editor_properties_color", c, 3);
            le.r = std::clamp(c[0], 0.0, 4.0);
            le.g = std::clamp(c[1], 0.0, 4.0);
            le.b = std::clamp(c[2], 0.0, 4.0);
            parse_fx_anim("ui_editor_properties_color", "tint.color", le.anim_color);
            parse_fx_script("ui_editor_properties_color", "tint.color", le.sc_color);
            break;
        }
        case EffectKind::Opacity: {
            double a = get_num("ui_editor_properties_opacity", 1.0);
            const char *akey = "ui_editor_properties_opacity";
            if (a == 1.0 && get_num("ui_editor_properties_alpha", 1.0) != 1.0) {
                a = get_num("ui_editor_properties_alpha", 1.0);
                akey = "ui_editor_properties_alpha";
            }
            le.alpha = std::clamp(a, 0.0, 4.0);
            parse_fx_anim(akey, "opacity.alpha", le.anim_alpha);
            parse_fx_script(akey, "opacity.alpha", le.sc_alpha);
            break;
        }
        case EffectKind::Brightness: {
            le.brightness = std::clamp(get_num("ui_editor_properties_brightness", 1.0), 0.0, 8.0);
            parse_fx_anim("ui_editor_properties_brightness", "brightness.value", le.anim_brightness);
            parse_fx_script("ui_editor_properties_brightness", "brightness.value", le.sc_brightness);
            break;
        }
        case EffectKind::Scroll: {
            double sp[2] = {0.2, 0.2}, rp[2] = {1.0, 1.0};
            get_vec("ui_editor_properties_speed", sp, 2);
            get_vec("ui_editor_properties_repeat", rp, 2);
            le.scroll_x = std::clamp(sp[0], -100.0, 100.0);
            le.scroll_y = std::clamp(sp[1], -100.0, 100.0);
            for (int k = 0; k < 2; k++) {
                if (!std::isfinite(rp[k]) || std::fabs(rp[k]) < 1e-3) rp[k] = rp[k] < 0.0 ? -0.01 : 0.01;
            }
            le.repeat_x = std::clamp(rp[0], -100.0, 100.0);
            le.repeat_y = std::clamp(rp[1], -100.0, 100.0);
            parse_fx_anim("ui_editor_properties_speed", "scroll.speed", le.anim_speed);
            parse_fx_anim("ui_editor_properties_repeat", "scroll.repeat", le.anim_repeat);
            parse_fx_script("ui_editor_properties_speed", "scroll.speed", le.sc_speed);
            parse_fx_script("ui_editor_properties_repeat", "scroll.repeat", le.sc_repeat);
            break;
        }
        case EffectKind::Blur: {
            double sc[2] = {1.0, 1.0};
            get_vec("ui_editor_properties_scale", sc, 2);
            le.blur_x = std::clamp(std::fabs(sc[0]), 0.0, 32.0);
            le.blur_y = std::clamp(std::fabs(sc[1]), 0.0, 32.0);
            parse_fx_anim("ui_editor_properties_scale", "blur.scale", le.anim_blur);
            parse_fx_script("ui_editor_properties_scale", "blur.scale", le.sc_blur);
            break;
        }
        case EffectKind::Hue: {
            double h = get_num("ui_editor_properties_hue", 0.0);
            le.hue = std::isfinite(h) ? h : 0.0;
            parse_fx_anim("ui_editor_properties_hue", "hue.value", le.anim_hue);
            parse_fx_script("ui_editor_properties_hue", "hue.value", le.sc_hue);
            break;
        }
        case EffectKind::Saturation: {
            le.saturation = std::clamp(get_num("ui_editor_properties_saturation", 1.0), 0.0, 4.0);
            parse_fx_anim("ui_editor_properties_saturation", "saturation.value", le.anim_saturation);
            parse_fx_script("ui_editor_properties_saturation", "saturation.value", le.sc_saturation);
            break;
        }
        case EffectKind::Contrast: {
            le.contrast = std::clamp(get_num("ui_editor_properties_contrast", 1.0), 0.0, 4.0);
            parse_fx_anim("ui_editor_properties_contrast", "contrast.value", le.anim_contrast);
            parse_fx_script("ui_editor_properties_contrast", "contrast.value", le.sc_contrast);
            break;
        }
        case EffectKind::Colorize: {
            double c[3] = {1.0, 1.0, 1.0};
            get_vec("ui_editor_properties_color", c, 3);
            le.colorize_r = std::clamp(c[0], 0.0, 4.0);
            le.colorize_g = std::clamp(c[1], 0.0, 4.0);
            le.colorize_b = std::clamp(c[2], 0.0, 4.0);
            const char *akey = "ui_editor_properties_strength";
            double a = get_num(akey, -1.0);
            if (a < 0.0) {
                akey = "ui_editor_properties_amount";
                a = get_num(akey, 1.0);
            }
            le.colorize_amount = std::clamp(a, 0.0, 4.0);
            parse_fx_anim("ui_editor_properties_color", "colorize.color", le.anim_colorize);
            parse_fx_script("ui_editor_properties_color", "colorize.color", le.sc_colorize);
            parse_fx_anim(akey, "colorize.amount", le.anim_amount);
            parse_fx_script(akey, "colorize.amount", le.sc_amount);
            break;
        }
        case EffectKind::Invert: {
            le.invert_amount = std::clamp(get_num("ui_editor_properties_amount", 1.0), 0.0, 1.0);
            parse_fx_anim("ui_editor_properties_amount", "invert.amount", le.anim_invert);
            parse_fx_script("ui_editor_properties_amount", "invert.amount", le.sc_invert);
            break;
        }
        case EffectKind::Vibrance: {
            le.vibrance = std::clamp(get_num("ui_editor_properties_vibrance", 0.0), -1.0, 4.0);
            parse_fx_anim("ui_editor_properties_vibrance", "vibrance.value", le.anim_vibrance);
            parse_fx_script("ui_editor_properties_vibrance", "vibrance.value", le.sc_vibrance);
            break;
        }
        case EffectKind::Levels: {
            le.levels_black = std::clamp(get_num("ui_editor_properties_black", 0.0), 0.0, 1.0);
            le.levels_white = std::clamp(get_num("ui_editor_properties_white", 1.0), 0.0, 1.0);
            if (!(le.levels_white > le.levels_black + 1e-3)) {
                if (le.levels_black > 0.999) le.levels_black = 0.999;
                le.levels_white = le.levels_black + 1e-3;
            }
            break;
        }
        case EffectKind::Sepia: {
            le.sepia_amount = std::clamp(get_num("ui_editor_properties_amount", 1.0), 0.0, 1.0);
            break;
        }
        case EffectKind::Temperature: {
            le.temperature = std::clamp(get_num("ui_editor_properties_temperature", 0.0), -1.0, 1.0);
            le.tint_amount = std::clamp(get_num("ui_editor_properties_tint", 0.0), -1.0, 1.0);
            break;
        }
        case EffectKind::Posterize: {
            le.posterize_levels = std::clamp(get_num("ui_editor_properties_levels", 4.0), 2.0, 16.0);
            break;
        }
        case EffectKind::Threshold: {
            le.threshold = std::clamp(get_num("ui_editor_properties_threshold", 0.5), 0.0, 1.0);
            break;
        }
        case EffectKind::DirectionalBlur: {
            double ang = get_num("ui_editor_properties_angle", 0.0);
            le.dir_angle = std::isfinite(ang) ? ang : 0.0;
            le.dir_length = std::clamp(get_num("ui_editor_properties_length", 1.0), 0.0, 8.0);
            break;
        }
        case EffectKind::Glow: {
            double sc[2] = {1.0, 1.0};
            get_vec("ui_editor_properties_scale", sc, 2);
            le.glow_x = std::clamp(std::fabs(sc[0]), 0.0, 32.0);
            le.glow_y = std::clamp(std::fabs(sc[1]), 0.0, 32.0);
            double gi = get_num("ui_editor_properties_intensity", -1.0);
            if (gi < 0.0) gi = get_num("ui_editor_properties_strength", 1.0);
            le.glow_intensity = std::clamp(gi, 0.0, 8.0);
            break;
        }
        case EffectKind::Bloom: {
            double sc[2] = {1.0, 1.0};
            get_vec("ui_editor_properties_scale", sc, 2);
            le.glow_x = std::clamp(std::fabs(sc[0]), 0.0, 32.0);
            le.glow_y = std::clamp(std::fabs(sc[1]), 0.0, 32.0);
            double gi = get_num("ui_editor_properties_intensity", -1.0);
            if (gi < 0.0) gi = get_num("ui_editor_properties_strength", 1.0);
            le.glow_intensity = std::clamp(gi, 0.0, 8.0);
            double th = get_num("ui_editor_properties_threshold", 0.5);
            le.glow_threshold = std::clamp(std::isfinite(th) ? th : 0.5, 0.0, 1.0);
            break;
        }
        case EffectKind::Pixelate: {
            double sc[2] = {1.0, 1.0};
            get_vec("ui_editor_properties_scale", sc, 2);
            le.pixel_x = std::clamp(std::fabs(sc[0]), 0.0, 8.0);
            le.pixel_y = std::clamp(std::fabs(sc[1]), 0.0, 8.0);
            break;
        }
        case EffectKind::ChromaticAberration: {
            double s = get_num("ui_editor_properties_strength", -1.0);
            if (s < 0.0) s = get_num("ui_editor_properties_amount", 0.2);
            le.chroma_strength = std::clamp(std::isfinite(s) ? s : 0.2, 0.0, 0.5);
            break;
        }
        case EffectKind::CustomShader: {
            /* M3.4a/c: project-local GLSL-subset post-effect passes chained (passes[].shader;
             * pass N>0 reads pass N-1 output as its primary sampler; passes[].textures maps
             * extra sampler2D names to project textures). */
            std::vector<std::shared_ptr<ShaderFx>> passes;
            std::string fail_msg;
            if (def_passes && def_passes->type == Json::Arr) {
                std::string effdir;
                size_t sl = file.find_last_of('/');
                if (sl != std::string::npos) effdir = file.substr(0, sl);
                for (const Json &p : def_passes->a) {
                    if (p.type != Json::Obj) continue;
                    std::string shader_rel;
                    if (!p.get("shader") || !fb_json_str(p.get("shader"), shader_rel) || shader_rel.empty()) continue;
                    std::vector<std::string> cands;
                    auto addc = [&](const std::string &s) {
                        if (!s.empty() && std::find(cands.begin(), cands.end(), s) == cands.end()) cands.push_back(s);
                    };
                    addc(shader_rel);
                    if (!effdir.empty()) addc(effdir + "/" + shader_rel);
                    addc("shaders/" + shader_rel);
                    std::string src, got_path;
                    for (const auto &c : cands) {
                        std::vector<uint8_t> bytes;
                        std::string rerr;
                        if (fb_vfs_read(vfs, c, bytes, rerr)) {
                            src.assign(bytes.begin(), bytes.end());
                            got_path = c;
                            break;
                        }
                    }
                    if (src.empty()) {
                        fail_msg = "shader '" + shader_rel + "' not found";
                        break;
                    }
                    auto fx = std::make_shared<ShaderFx>();
                    std::string serr;
                    if (!glsl_compile_shaderfx(src, *fx, serr)) {
                        fail_msg = "shader '" + got_path + "' ignored (" + serr + ")";
                        break;
                    }
                    /* M3.4l: optional vertex stage for this pass ("vertexshader": path .vert/.glsl). */
                    std::string vs_rel;
                    if (p.get("vertexshader") && fb_json_str(p.get("vertexshader"), vs_rel) && !vs_rel.empty()) {
                        std::vector<std::string> vcands;
                        auto addvc = [&](const std::string &s) {
                            if (!s.empty() && std::find(vcands.begin(), vcands.end(), s) == vcands.end())
                                vcands.push_back(s);
                        };
                        addvc(vs_rel);
                        if (!effdir.empty()) addvc(effdir + "/" + vs_rel);
                        addvc("shaders/" + vs_rel);
                        std::string vsrc, vgot;
                        for (const auto &c : vcands) {
                            std::vector<uint8_t> bytes;
                            std::string rerr;
                            if (fb_vfs_read(vfs, c, bytes, rerr)) {
                                vsrc.assign(bytes.begin(), bytes.end());
                                vgot = c;
                                break;
                            }
                        }
                        if (vsrc.empty()) {
                            fail_msg = "vertex shader '" + vs_rel + "' not found";
                            break;
                        }
                        auto vfx = std::make_shared<ShaderFx>();
                        std::string verr;
                        if (!glsl_compile_vertexfx(vsrc, *vfx, verr)) {
                            fail_msg = "vertex shader '" + vgot + "' ignored (" + verr + ")";
                            break;
                        }
                        fx->vertex = std::move(vfx);
                    }
                    fb_load_shader_uniforms(*fx, inst_passes, def_passes, label, diag, true, &vfs);
                    if (fx->vertex)
                        fb_load_shader_uniforms(*fx->vertex, inst_passes, def_passes, label, diag, false, &vfs);
                    if (fx->prog && fx->prog->samplers.size() > 1) {
                        const Json *ptex = p.get("textures");
                        for (size_t si = 1; si < fx->prog->samplers.size(); si++) {
                            const std::string &sname = fx->prog->samplers[si];
                            std::string tref;
                            if (ptex && ptex->type == Json::Obj && ptex->get(sname.c_str()))
                                fb_json_str(ptex->get(sname.c_str()), tref);
                            if (tref.empty()) {
                                fail_msg = "pass sampler '" + sname + "' has no textures entry";
                                break;
                            }
                            std::string terr;
                            auto tex = fb_load_texture(texcache, tref, file, terr);
                            if (!tex || !tex->valid_image(0)) {
                                fail_msg = "pass texture '" + tref + "' missing";
                                break;
                            }
                            fx->extra_tex.push_back({sname, tex});
                        }
                        if (!fail_msg.empty()) break;
                    }
                    passes.push_back(fx);
                }
            }
            if (!fail_msg.empty()) {
                diag.add("%s: custom shader %s; effect ignored", label.c_str(), fail_msg.c_str());
                break;
            }
            if (passes.empty()) {
                diag.add("%s: custom shader effect has no passes[].shader; effect ignored", label.c_str());
                break;
            }
            le.shader_passes = std::move(passes);
            break;
        }
        }
        L.effects.push_back(le);
    }
}

/* ---------------- M3.1c particle subset: parsing + CPU simulation ---------------- */

static double fb_pj_num(const Json *o, const char *key, double fill) {
    if (o && o->type == Json::Obj) {
        const Json *v = o->get(key);
        double x = fill;
        if (v && fb_json_num(v, x) && std::isfinite(x)) return x;
    }
    return fill;
}

static void fb_pj_vec(const Json *o, const char *key, double *out, int n, const double *fill) {
    for (int i = 0; i < n; i++) out[i] = fill ? fill[i] : 0.0;
    if (!o || o->type != Json::Obj) return;
    const Json *v = o->get(key);
    if (!v) return;
    double t[4] = {0, 0, 0, 0};
    int got = fb_json_vec(v, t, n);
    if (got > 0)
        for (int i = 0; i < got && i < n; i++) out[i] = std::isfinite(t[i]) ? t[i] : out[i];
}

/* ---------------- M3.2f noise (clean-room gradient noise for particle turbulence) ---------------- */
static const double kNoiseEdges[12][3] = {
    {1, 1, 0},  {-1, 1, 0},  {1, -1, 0}, {-1, -1, 0}, {1, 0, 1},  {-1, 0, 1},
    {1, 0, -1}, {-1, 0, -1}, {0, 1, 1},  {0, -1, 1},  {0, 1, -1}, {0, -1, -1},
};

static uint64_t fb_noise_hash(uint64_t seed, int64_t x, int64_t y, int64_t z) {
    static const uint64_t mixes[3] = {0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full,
                                      0x165667B19E3779F9ull};
    const int64_t at[3] = {x, y, z};
    uint64_t h = seed;
    for (int a = 0; a < 3; a++) {
        h ^= (uint64_t)at[a] * mixes[a];
        h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    }
    return h ^ (h >> 31);
}

static inline double fb_noise_ease(double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }

/* One smooth gradient noise about -1..1; same for a seed everywhere. */
static double fb_noise3(uint64_t seed, double x, double y, double z) {
    const double cell[3] = {std::floor(x), std::floor(y), std::floor(z)};
    const double within[3] = {x - cell[0], y - cell[1], z - cell[2]};
    const double eased[3] = {fb_noise_ease(within[0]), fb_noise_ease(within[1]), fb_noise_ease(within[2])};
    double total = 0.0;
    for (int corner = 0; corner < 8; corner++) {
        const int side[3] = {corner & 1, (corner >> 1) & 1, (corner >> 2) & 1};
        uint64_t hash = fb_noise_hash(seed, (int64_t)cell[0] + side[0], (int64_t)cell[1] + side[1],
                                      (int64_t)cell[2] + side[2]);
        const double *g = kNoiseEdges[(size_t)(hash % 12ull)];
        double dot = 0.0, weight = 1.0;
        for (int axis = 0; axis < 3; axis++) {
            dot += g[axis] * (within[axis] - (double)side[axis]);
            weight *= side[axis] ? eased[axis] : (1.0 - eased[axis]);
        }
        total += dot * weight;
    }
    return std::clamp(total, -1.0, 1.0);
}

/* Three noises sharing the lattice and weights (one push direction per corner hash). */
static void fb_noise_field(uint64_t seed, double x, double y, double z, double out[3]) {
    const double cell[3] = {std::floor(x), std::floor(y), std::floor(z)};
    const double within[3] = {x - cell[0], y - cell[1], z - cell[2]};
    const double eased[3] = {fb_noise_ease(within[0]), fb_noise_ease(within[1]), fb_noise_ease(within[2])};
    double total[3] = {0.0, 0.0, 0.0};
    for (int corner = 0; corner < 8; corner++) {
        const int side[3] = {corner & 1, (corner >> 1) & 1, (corner >> 2) & 1};
        double weight = 1.0, offset[3];
        for (int axis = 0; axis < 3; axis++) {
            offset[axis] = within[axis] - (double)side[axis];
            weight *= side[axis] ? eased[axis] : (1.0 - eased[axis]);
        }
        uint64_t hash = fb_noise_hash(seed, (int64_t)cell[0] + side[0], (int64_t)cell[1] + side[1],
                                      (int64_t)cell[2] + side[2]);
        for (int n = 0; n < 3; n++) {
            const double *g = kNoiseEdges[(size_t)(((hash >> (n * 21)) & 0x1FFFFFull) % 12ull)];
            double dot = g[0] * offset[0] + g[1] * offset[1] + g[2] * offset[2];
            total[n] += dot * weight;
        }
    }
    for (int n = 0; n < 3; n++) out[n] = std::clamp(total[n], -1.0, 1.0);
}

static double fb_prng(uint64_t &s) {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return (double)(s >> 11) * (1.0 / 9007199254740992.0);
}

static double fb_prange(uint64_t &s, double lo, double hi, double exponent) {
    double r = fb_prng(s);
    if (exponent != 1.0 && exponent > 0.0) r = std::pow(r, exponent);
    if (hi < lo) {
        double t = lo;
        lo = hi;
        hi = t;
    }
    return lo + (hi - lo) * r;
}

static bool fb_p_parse(const Vfs &vfs, TexCache &cache, const Json *obj, const std::string &label,
                       std::shared_ptr<ParticleSystem> &out, Diag &diag, const std::string *direct_file = nullptr,
                       int depth = 0) {
    auto refuse = [&](const std::string &why) {
        diag.add("%s: particle layer skipped (%s)", label.c_str(), why.c_str());
        return false;
    };
    std::string pfile;
    if (direct_file) {
        pfile = *direct_file;
    } else if (obj && obj->get("particle")) {
        fb_json_str(obj->get("particle"), pfile);
    }
    if (pfile.empty()) return refuse("no particle file");
    std::vector<uint8_t> bytes;
    std::string rerr;
    if (!fb_vfs_read(vfs, pfile, bytes, rerr)) return refuse(rerr);
    Json root;
    std::string jerr;
    if (!fb_parse_json(bytes.data(), bytes.size(), root, jerr) || root.type != Json::Obj) {
        char b[160];
        snprintf(b, sizeof(b), "bytes %zu, %s", bytes.size(), jerr.empty() ? "not an object" : jerr.c_str());
        return refuse("particle file '" + pfile + "' is not valid JSON (" + b + ")");
    }
    auto ps = std::make_shared<ParticleSystem>();
    double flags_d = fb_pj_num(&root, "flags", 0.0);
    if (flags_d < 0.0 || flags_d != std::floor(flags_d) || ((int)flags_d & ~1) != 0)
        return refuse("unsupported particle flags");
    ps->world_space = ((int)flags_d & 1) != 0;
    ps->max = (int)std::clamp(fb_pj_num(&root, "maxcount", 100.0), 0.0, 2000.0);
    ps->warmup = std::clamp(fb_pj_num(&root, "starttime", 0.0), 0.0, 30.0);
    std::string amode;
    if (root.get("animationmode")) fb_json_str(root.get("animationmode"), amode);
    if (amode.empty() || amode == "sequence") ps->animation_random = false;
    else if (amode == "randomframe") ps->animation_random = true;
    else return refuse("unsupported particle sprite animation mode '" + amode + "'");
    ps->sequence_mult = std::clamp(fb_pj_num(&root, "sequencemultiplier", 1.0), 0.001, 1000.0);
    if (const Json *ch = root.get("children"); ch && ch->type == Json::Arr && !ch->a.empty()) {
        if (ch->a.size() > 8) return refuse("more than 8 child particle systems");
        if (depth >= 2) return refuse("child particle systems nested too deep");
        for (const Json &cj : ch->a) {
            if (cj.type != Json::Obj) return refuse("bad child particle system entry");
            std::string ctype = "static";
            if (cj.get("type")) fb_json_str(cj.get("type"), ctype);
            int tie = 0;
            if (ctype.empty() || ctype == "static") tie = 0;
            else if (ctype == "eventfollow") tie = 1;
            else if (ctype == "eventspawn") tie = 2;
            else if (ctype == "eventdeath") tie = 3;
            else return refuse("child particle system type '" + ctype + "' unsupported");
            if (fb_pj_num(&cj, "probability", 1.0) < 1.0) return refuse("child particle systems let out by chance unsupported");
            if (fb_pj_num(&cj, "flags", 0.0) != 0.0 || fb_pj_num(&cj, "controlpointstartindex", 0.0) != 0.0)
                return refuse("child particle system flags/control points unsupported");
            std::string cfile;
            if (!cj.get("name") || !fb_json_str(cj.get("name"), cfile) || cfile.empty())
                return refuse("child particle system without a file");
            double d_one[3] = {1.0, 1.0, 1.0}, d_zero[3] = {0.0, 0.0, 0.0};
            ParticleChild pc;
            pc.tie = tie;
            fb_pj_vec(&cj, "origin", pc.origin, 3, d_zero);
            fb_pj_vec(&cj, "scale", pc.scale, 3, d_one);
            fb_pj_vec(&cj, "angles", pc.angles, 3, d_zero);
            if (tie != 0) {
                if (std::fabs(pc.scale[0] - 1.0) > 1e-9 || std::fabs(pc.scale[1] - 1.0) > 1e-9 ||
                    std::fabs(pc.angles[0]) > 1e-9 || std::fabs(pc.angles[1]) > 1e-9 || std::fabs(pc.angles[2]) > 1e-9)
                    return refuse("a scaled or turned child following particles is unsupported");
            }
            std::string clabel = label + " child (" + cfile + ")";
            if (!fb_p_parse(vfs, cache, nullptr, clabel, pc.sys, diag, &cfile, depth + 1))
                return refuse("child particle system '" + cfile + "' could not be loaded");
            if (cj.get("maxcount")) {
                pc.sys->max = (int)std::clamp(fb_pj_num(&cj, "maxcount", (double)pc.sys->max), 0.0, 2000.0);
            }
            if (tie != 0) pc.sys->suppress_emission = true;
            ps->children.push_back(std::move(pc));
        }
    }
    if (const Json *cps = root.get("controlpoint"); cps && cps->type == Json::Arr) {
        for (const Json &cj : cps->a) {
            if (cj.type != Json::Obj) continue;
            double idv = fb_pj_num(&cj, "id", -1.0);
            if (!std::isfinite(idv) || idv < 0.0 || idv >= 8.0 || idv != std::floor(idv)) continue;
            ParticleControl c;
            double z3[3] = {0, 0, 0};
            fb_pj_vec(&cj, "offset", c.offset, 3, z3);
            double fl = fb_pj_num(&cj, "flags", 0.0);
            if (fl < 0.0 || fl != std::floor(fl)) return refuse("bad control point flags");
            uint32_t uf = (uint32_t)fl;
            c.pointer = (uf & 1u) != 0u;
            c.unknown = (uf & ~1u) != 0u;
            bool lp = false;
            if (const Json *lt = cj.get("locktopointer"); lt && fb_json_bool(lt, lp) && lp) c.pointer = true;
            ps->controls[(size_t)(int)idv] = c;
        }
    }
    if (const Json *rd = root.get("renderer"); rd && rd->type == Json::Arr && !rd->a.empty()) {
        if (rd->a.size() != 1) return refuse("only one particle renderer is supported");
        const Json &r = rd->a[0];
        std::string nm, ori;
        if (r.type == Json::Obj && r.get("name")) fb_json_str(r.get("name"), nm);
        if (nm == "sprite") {
            if (r.type == Json::Obj && r.get("orientation")) fb_json_str(r.get("orientation"), ori);
            if (!ori.empty() && ori != "screen") return refuse("particle sprite orientation unsupported");
            ps->renderer_kind = 0;
        } else if (nm == "spritetrail") {
            ps->renderer_kind = 1;
            auto field = [&](const char *k, double fill) {
                return std::clamp(fb_pj_num(&r, k, fill), 0.0, 10000.0);
            };
            ps->trail_length = field("length", 0.05);
            ps->trail_min = field("minlength", 0.0);
            ps->trail_max = std::max(ps->trail_min, field("maxlength", 10.0));
        } else if (nm == "ropetrail") {
            ps->renderer_kind = 2;
            ps->trail_length = std::clamp(fb_pj_num(&r, "length", 1.0), 0.0, 60.0);
        } else {
            return refuse("particle renderer '" + (nm.empty() ? std::string("?") : nm) + "' unsupported");
        }
    }
    const Json *ems = root.get("emitter");
    if (!ems || ems->type != Json::Arr || ems->a.empty()) return refuse("particle system has no emitter");
    if (ems->a.size() > 8) return refuse("too many particle emitters");
    for (const Json &ej : ems->a) {
        if (ej.type != Json::Obj) return refuse("bad emitter entry");
        std::string nm;
        if (ej.get("name")) fb_json_str(ej.get("name"), nm);
        ParticleEmitter em;
        if (nm == "boxrandom") em.shape = 0;
        else if (nm == "sphererandom") em.shape = 1;
        else return refuse("emitter '" + nm + "' unsupported");
        if (fb_pj_num(&ej, "flags", 0.0) != 0.0 || fb_pj_num(&ej, "duration", 0.0) != 0.0)
            return refuse("emitter flags/duration unsupported");
        em.rate = std::clamp(fb_pj_num(&ej, "rate", 5.0), 0.0, 100000.0);
        em.burst = (int)std::clamp(fb_pj_num(&ej, "instantaneous", 0.0), 0.0, 10000.0);
        double z3[3] = {0, 0, 0};
        fb_pj_vec(&ej, "origin", em.origin, 3, z3);
        double dirfill[3] = {1, 1, 0};
        fb_pj_vec(&ej, "directions", em.directions, 3, dirfill);
        if (em.shape == 0) {
            double mn[3] = {0, 0, 0}, mx[3] = {256, 256, 256};
            fb_pj_vec(&ej, "distancemin", em.min, 3, mn);
            fb_pj_vec(&ej, "distancemax", em.max, 3, mx);
            for (int a = 0; a < 3; a++) {
                em.min[a] = std::max(0.0, em.min[a]);
                em.max[a] = std::max(em.min[a], em.max[a]);
            }
            em.speed_min = em.speed_max = 0.0;
        } else {
            double dmin = std::max(0.0, fb_pj_num(&ej, "distancemin", 0.0));
            double dmax = std::max(dmin, fb_pj_num(&ej, "distancemax", 256.0));
            em.min[0] = em.min[1] = dmin;
            em.max[0] = em.max[1] = dmax;
            em.speed_min = fb_pj_num(&ej, "speedmin", 0.0);
            em.speed_max = std::max(em.speed_min, fb_pj_num(&ej, "speedmax", 0.0));
        }
        ps->emitters.push_back(em);
    }
    if (const Json *inits = root.get("initializer"); inits && inits->type == Json::Arr) {
        for (const Json &ij : inits->a) {
            if (ij.type != Json::Obj) continue;
            std::string nm;
            if (ij.get("name")) fb_json_str(ij.get("name"), nm);
            double ex = std::clamp(fb_pj_num(&ij, "exponent", 1.0), 0.01, 100.0);
            if (nm == "turbulentvelocityrandom") {
                /* M3.2f: a starting velocity along `forward`, turned by `offset` and by noise
                 * over the birth time; speed/speed and phase ranges per particle. */
                ParticleSpawn &sp = ps->spawn;
                sp.has_turbulent = true;
                double f0[3] = {0.0, 1.0, 0.0};
                fb_pj_vec(&ij, "forward", sp.turb_forward, 3, f0);
                sp.turb_offset = fb_pj_num(&ij, "offset", 0.0);
                sp.turb_scale = fb_pj_num(&ij, "scale", 1.0);
                sp.turb_timescale = std::clamp(fb_pj_num(&ij, "timescale", 1.0), 0.001, 1000.0);
                double lo = fb_pj_num(&ij, "speedmin", 100.0);
                double hi = std::max(lo, fb_pj_num(&ij, "speedmax", 250.0));
                sp.turb_speed[0] = lo;
                sp.turb_speed[1] = hi;
                double p0 = fb_pj_num(&ij, "phasemin", 0.0), p1 = fb_pj_num(&ij, "phasemax", 0.1);
                if (p1 < p0) std::swap(p0, p1);
                sp.turb_phase[0] = p0;
                sp.turb_phase[1] = p1;
            } else if (nm == "lifetimerandom") {
                double lo = fb_pj_num(&ij, "min", 1.0), hi = fb_pj_num(&ij, "max", 1.0);
                if (hi < lo) std::swap(lo, hi);
                ps->spawn.life = {std::clamp(lo, 0.001, 600.0), std::clamp(hi, 0.001, 600.0), ex};
            } else if (nm == "sizerandom") {
                ps->spawn.size = {fb_pj_num(&ij, "min", 20.0), fb_pj_num(&ij, "max", 20.0), ex};
            } else if (nm == "alpharandom") {
                ps->spawn.alpha = {fb_pj_num(&ij, "min", 1.0), fb_pj_num(&ij, "max", 1.0), ex};
            } else if (nm == "rotationrandom" || nm == "angularvelocityrandom") {
                double z3[3] = {0, 0, 0};
                ParticleVecRange r{{0, 0, 0}, {0, 0, 0}, ex};
                fb_pj_vec(&ij, "min", r.lo, 3, z3);
                fb_pj_vec(&ij, "max", r.hi, 3, z3);
                if (nm == "rotationrandom") ps->spawn.rotation = {r.lo[0], r.hi[0], ex};
                else ps->spawn.spin = {r.lo[0], r.hi[0], ex};
            } else if (nm == "colorrandom") {
                double c255[3] = {255, 255, 255};
                ParticleVecRange r{{1, 1, 1}, {1, 1, 1}, ex};
                fb_pj_vec(&ij, "min", r.lo, 3, c255);
                fb_pj_vec(&ij, "max", r.hi, 3, c255);
                for (int k = 0; k < 3; k++) {
                    r.lo[k] = std::clamp(r.lo[k] / 255.0, 0.0, 1.0);
                    r.hi[k] = std::clamp(r.hi[k] / 255.0, 0.0, 1.0);
                }
                ps->spawn.color = r;
            } else if (nm == "velocityrandom") {
                double z3[3] = {0, 0, 0};
                ParticleVecRange r{{0, 0, 0}, {0, 0, 0}, ex};
                fb_pj_vec(&ij, "min", r.lo, 3, z3);
                fb_pj_vec(&ij, "max", r.hi, 3, z3);
                ps->spawn.velocity = r;
            } else {
                return refuse("particle initializer '" + nm + "' unsupported");
            }
        }
    }
    if (const Json *ops = root.get("operator"); ops && ops->type == Json::Arr) {
        for (const Json &oj : ops->a) {
            if (oj.type != Json::Obj) continue;
            std::string nm;
            if (oj.get("name")) fb_json_str(oj.get("name"), nm);
            ParticleOp op;
            if (nm == "movement") {
                op.kind = ParticleOp::Movement;
                double z3[3] = {0, 0, 0};
                fb_pj_vec(&oj, "gravity", op.gravity, 3, z3);
                op.drag = std::max(0.0, fb_pj_num(&oj, "drag", 0.0));
            } else if (nm == "alphafade") {
                op.kind = ParticleOp::AlphaFade;
                op.fade_in = std::clamp(fb_pj_num(&oj, "fadeintime", 0.5), 0.0, 1.0);
                op.fade_out = std::clamp(fb_pj_num(&oj, "fadeouttime", 0.5), 0.0, 1.0);
            } else if (nm == "sizechange" || nm == "alphachange") {
                op.kind = nm == "sizechange" ? ParticleOp::SizeChange : ParticleOp::AlphaChange;
                op.t0 = fb_pj_num(&oj, "starttime", 0.0);
                op.t1 = fb_pj_num(&oj, "endtime", 1.0);
                op.start = fb_pj_num(&oj, "startvalue", 1.0);
                op.end = fb_pj_num(&oj, "endvalue", 0.0);
            } else if (nm == "colorchange") {
                op.kind = ParticleOp::ColorChange;
                op.t0 = fb_pj_num(&oj, "starttime", 0.0);
                op.t1 = fb_pj_num(&oj, "endtime", 1.0);
                double one[3] = {1, 1, 1};
                fb_pj_vec(&oj, "startvalue", op.start3, 3, one);
                fb_pj_vec(&oj, "endvalue", op.end3, 3, one);
            } else if (nm == "oscillatealpha" || nm == "oscillatesize" || nm == "oscillateposition") {
                op.kind = nm == "oscillatealpha"   ? ParticleOp::OscillateAlpha
                          : nm == "oscillatesize"  ? ParticleOp::OscillateSize
                                                   : ParticleOp::OscillatePlace;
                double f0 = fb_pj_num(&oj, "frequencymin", 0.0), f1 = fb_pj_num(&oj, "frequencymax", 10.0);
                if (f1 < f0) std::swap(f0, f1);
                double s0 = fb_pj_num(&oj, "scalemin", 0.0), s1 = fb_pj_num(&oj, "scalemax", 1.0);
                if (s1 < s0) std::swap(s0, s1);
                double p0 = fb_pj_num(&oj, "phasemin", 0.0), p1 = fb_pj_num(&oj, "phasemax", 6.28318530717958647692);
                if (p1 < p0) std::swap(p0, p1);
                op.frequency[0] = f0;
                op.frequency[1] = f1;
                op.osc_scale[0] = s0;
                op.osc_scale[1] = s1;
                op.phase[0] = p0;
                op.phase[1] = p1;
                double mfill[3] = {1.0, 1.0, 0.0};
                fb_pj_vec(&oj, "mask", op.mask, 3, mfill);
                auto bnd = [&](const char *k, double fill) {
                    return std::clamp(fb_pj_num(&oj, k, fill), 0.0, 1.0);
                };
                op.blend[0] = bnd("blendinstart", 0.0);
                op.blend[1] = bnd("blendinend", 0.0);
                op.blend[2] = bnd("blendoutstart", 1.0);
                op.blend[3] = bnd("blendoutend", 1.0);
            } else if (nm == "turbulence") {
                op.kind = ParticleOp::Turbulence;
                op.turb_scale = fb_pj_num(&oj, "scale", 0.01);
                op.turb_timescale = std::clamp(fb_pj_num(&oj, "timescale", 1.0), 0.001, 1000.0);
                double lo = fb_pj_num(&oj, "speedmin", 500.0), hi = std::max(lo, fb_pj_num(&oj, "speedmax", 1000.0));
                op.turb_speed[0] = lo;
                op.turb_speed[1] = hi;
                double p0 = fb_pj_num(&oj, "phasemin", 0.0), p1 = fb_pj_num(&oj, "phasemax", 0.1);
                if (p1 < p0) std::swap(p0, p1);
                op.turb_phase[0] = p0;
                op.turb_phase[1] = p1;
                double mfill[3] = {1.0, 1.0, 0.0};
                fb_pj_vec(&oj, "mask", op.mask, 3, mfill);
                auto bnd = [&](const char *k, double fill) {
                    return std::clamp(fb_pj_num(&oj, k, fill), 0.0, 1.0);
                };
                op.blend[0] = bnd("blendinstart", 0.0);
                op.blend[1] = bnd("blendinend", 0.0);
                op.blend[2] = bnd("blendoutstart", 1.0);
                op.blend[3] = bnd("blendoutend", 1.0);
            } else if (nm == "controlpointattract") {
                op.kind = ParticleOp::ControlPointAttract;
                double cp = fb_pj_num(&oj, "controlpoint", 0.0);
                if (!std::isfinite(cp) || cp != std::floor(cp) || cp < 0.0 || cp >= 8.0)
                    return refuse("controlpointattract needs a control point 0..7");
                int ci = (int)cp;
                if (ps->controls[(size_t)ci].unknown) return refuse("control point flags unsupported");
                if (fb_pj_num(&oj, "flags", 0.0) != 0.0) return refuse("controlpointattract flags unsupported");
                op.control = ci;
                double z3[3] = {0, 0, 0};
                fb_pj_vec(&oj, "origin", op.attract_origin, 3, z3);
                op.attract_scale = fb_pj_num(&oj, "scale", 0.0);
                op.attract_threshold = std::max(0.0, fb_pj_num(&oj, "threshold", 128.0));
                auto bnd = [&](const char *k, double fill) {
                    return std::clamp(fb_pj_num(&oj, k, fill), 0.0, 1.0);
                };
                op.blend[0] = bnd("blendinstart", 0.0);
                op.blend[1] = bnd("blendinend", 0.0);
                op.blend[2] = bnd("blendoutstart", 1.0);
                op.blend[3] = bnd("blendoutend", 1.0);
            } else {
                return refuse("particle operator '" + nm + "' unsupported");
            }
            ps->ops.push_back(op);
        }
    }
    std::string matfile;
    if (root.get("material")) fb_json_str(root.get("material"), matfile);
    if (matfile.empty()) return refuse("no particle material");
    std::vector<uint8_t> mb;
    std::string me;
    if (!fb_vfs_read(vfs, matfile, mb, me)) return refuse(me);
    Json mat;
    std::string mjerr;
    if (!fb_parse_json(mb.data(), mb.size(), mat, mjerr) || mat.type != Json::Obj)
        return refuse("particle material is not valid JSON");
    const Json *passes = mat.get("passes");
    if (!passes || passes->type != Json::Arr || passes->a.empty() || passes->a[0].type != Json::Obj)
        return refuse("particle material has no pass");
    const Json &p0 = passes->a[0];
    std::string shader;
    if (p0.get("shader")) fb_json_str(p0.get("shader"), shader);
    if (!shader.empty() && shader != "genericparticle")
        return refuse("particle shader '" + shader + "' unsupported");
    if (const Json *combos = p0.get("combos"); combos && combos->type == Json::Obj) {
        for (const auto &kv : combos->o) {
            double cv = 0.0;
            if (fb_json_num(&kv.second, cv) && cv != 0.0)
                return refuse("particle shader combo '" + kv.first + "' unsupported");
        }
    }
    std::string blending = "translucent";
    if (p0.get("blending")) fb_json_str(p0.get("blending"), blending);
    if (blending == "translucent" || blending.empty()) {
        ps->additive = false;
    } else if (blending == "additive") {
        ps->additive = true;
    } else if (blending == "normal" || blending == "disabled" || blending == "opaque") {
        ps->additive = false;
        ps->opaque = true;
    } else {
        return refuse("particle blending '" + blending + "' unsupported");
    }
    if (const Json *cs = p0.get("constantshadervalues"); cs && cs->type == Json::Obj) {
        for (const auto &kv : cs->o) {
            if (kv.first == "ui_editor_properties_overbright") {
                double ob = 1.0;
                if (fb_json_num(&kv.second, ob) && std::isfinite(ob)) ps->overbright = std::clamp(ob, 0.0, 100.0);
            } else {
                return refuse("particle material constant '" + kv.first + "' unsupported");
            }
        }
    }
    std::string tex_raw;
    const Json *textures = p0.get("textures");
    if (textures && textures->type == Json::Arr && !textures->a.empty()) {
        const Json *t0 = fb_dyn_value(&textures->a[0]);
        if (t0 && t0->type == Json::Str) tex_raw = t0->s;
    }
    if (tex_raw.empty() || tex_raw.rfind("_rt_", 0) == 0) return refuse("particle material needs one texture");
    std::string terr;
    ps->tex = fb_load_texture(cache, tex_raw, matfile, terr);
    if (!ps->tex) return refuse(terr);
    if (!ps->tex->frames.empty()) {
        const TexFrame &f0 = ps->tex->frames[0];
        for (const TexFrame &f : ps->tex->frames) {
            if (std::fabs(f.ax - f0.ax) > 1e-6 || std::fabs(f.ay - f0.ay) > 1e-6 || std::fabs(f.bx - f0.bx) > 1e-6 ||
                std::fabs(f.by - f0.by) > 1e-6)
                return refuse("animated particle sprites need equal frame sizes");
        }
    }
    /* Layer-level instanceoverride scales the system's values at run time (factors 0..100;
     * colorn is 0..1 rgb, older color is 0..255 rgb). A scripted entry ({value, script})
     * keeps its default as the base and is evaluated per spawn/step (M3.2j). */
    if (const Json *ov = obj ? obj->get("instanceoverride") : nullptr; ov && ov->type == Json::Obj) {
        const bool has_colorn = ov->get("colorn") != nullptr;
        for (const auto &kv : ov->o) {
            const std::string &k = kv.first;
            const Json &v = kv.second;
            if (k == "id") continue;
            const bool scripted = fb_prop_script_src(&v) != nullptr;
            if (v.type == Json::Obj && v.get("animation") && !scripted) continue;
            if (k == "color" && has_colorn) continue;
            auto factor = [&](double &f) {
                if (scripted) {
                    double bv = 1.0;
                    if (fb_json_num(&v, bv)) f = bv;
                } else if (!fb_json_num(&v, f)) {
                    f = std::nan("");
                }
                if (!std::isfinite(f) || f < 0.0 || f > 100.0) {
                    diag.add("%s: particle layer skipped (override '%s' out of range)", label.c_str(), k.c_str());
                    return false;
                }
                return true;
            };
            double *slot = nullptr;
            PropScript *psc = nullptr;
            if (k == "count") {
                slot = &ps->ov_count;
                psc = &ps->sc_ov_count;
            } else if (k == "rate") {
                slot = &ps->ov_rate;
                psc = &ps->sc_ov_rate;
            } else if (k == "lifetime") {
                slot = &ps->ov_lifetime;
                psc = &ps->sc_ov_lifetime;
            } else if (k == "size") {
                slot = &ps->ov_size;
                psc = &ps->sc_ov_size;
            } else if (k == "alpha") {
                slot = &ps->ov_alpha;
                psc = &ps->sc_ov_alpha;
            } else if (k == "speed") {
                slot = &ps->ov_speed;
                psc = &ps->sc_ov_speed;
            } else if (k == "colorn" || k == "color") {
                const double div = k == "color" ? 255.0 : 1.0;
                double t[3] = {1, 1, 1};
                double s = 0.0;
                if (fb_json_num(&v, s) && std::isfinite(s)) {
                    for (int c = 0; c < 3; c++) t[c] = s;
                } else {
                    double got3[3] = {1, 1, 1};
                    int n = fb_json_vec(&v, got3, 3);
                    if (n > 0)
                        for (int c = 0; c < 3; c++) t[c] = c < n ? got3[c] : got3[0];
                }
                for (int c = 0; c < 3; c++) ps->ov_color[c] = std::clamp(t[c] / div, 0.0, 10.0);
                if (scripted) {
                    std::string pn = "instanceoverride." + k;
                    (void)fb_compile_script(&v, label, pn.c_str(), ps->sc_ov_color, diag, &vfs);
                }
                continue;
            } else {
                diag.add("%s: particle layer skipped (unsupported override '%s')", label.c_str(), k.c_str());
                return false;
            }
            double f = 1.0;
            if (!factor(f)) return false;
            *slot = f;
            if (scripted) {
                std::string pn = "instanceoverride." + k;
                (void)fb_compile_script(&v, label, pn.c_str(), *psc, diag, &vfs);
            }
        }
        if (!ps->sc_ov_lifetime.has() && ps->ov_lifetime < 0.001) {
            diag.add("%s: particle layer skipped (override leaves no lifetime)", label.c_str());
            return false;
        }
    }
    out = ps;
    return true;
}

/* Effective instanceoverride values at `now` (scripts override base factors when they return
 * a usable value; static overrides just return their stored bases). */
struct ParticleOv {
    double count = 1.0, rate = 1.0, lifetime = 1.0, size = 1.0, alpha = 1.0, speed = 1.0;
    double color[3] = {1.0, 1.0, 1.0};
};

static ParticleOv fb_p_eval_ov(const ParticleSystem &ps, double now) {
    ParticleOv o;
    o.count = ps.ov_count;
    o.rate = ps.ov_rate;
    o.lifetime = ps.ov_lifetime;
    o.size = ps.ov_size;
    o.alpha = ps.ov_alpha;
    o.speed = ps.ov_speed;
    for (int c = 0; c < 3; c++) o.color[c] = ps.ov_color[c];
    ScriptValue r;
    const ScriptCtx *ctx = ps.script_ctx;
    auto ev1 = [&](const PropScript &sc, double base, double &out) {
        if (!sc.has()) return;
        if (fb_script_eval(sc, ScriptValue::number(base), now, r, ctx)) {
            double v = 0.0;
            if (fb_script_to_num(r, v) && std::isfinite(v)) out = std::clamp(v, 0.0, 100.0);
        }
    };
    ev1(ps.sc_ov_count, ps.ov_count, o.count);
    ev1(ps.sc_ov_rate, ps.ov_rate, o.rate);
    ev1(ps.sc_ov_lifetime, ps.ov_lifetime, o.lifetime);
    ev1(ps.sc_ov_size, ps.ov_size, o.size);
    ev1(ps.sc_ov_alpha, ps.ov_alpha, o.alpha);
    ev1(ps.sc_ov_speed, ps.ov_speed, o.speed);
    if (ps.sc_ov_color.has()) {
        ScriptValue arg = ScriptValue::array({ScriptValue::number(ps.ov_color[0]),
                                              ScriptValue::number(ps.ov_color[1]),
                                              ScriptValue::number(ps.ov_color[2])});
        if (fb_script_eval(ps.sc_ov_color, arg, now, r, ctx)) {
            double v[3];
            if (fb_script_to_vec(r, v, 3))
                for (int c = 0; c < 3; c++) o.color[c] = std::clamp(v[c], 0.0, 10.0);
        }
    }
    o.lifetime = std::clamp(o.lifetime, 0.001, 100.0);
    return o;
}

static void fb_p_event_burst(ParticleSystem &child, double px, double py);

static bool fb_p_spawn_one(ParticleSystem &ps, int ei, bool at_pos = false, double ax = 0.0, double ay = 0.0) {
    const ParticleOv ov = fb_p_eval_ov(ps, ps.script_now);
    const int eff_max = (int)std::clamp((double)std::llround((double)ps.max * std::clamp(ov.count, 0.0, 100.0)), 0.0,
                                        (double)ps.parts.size());
    int slot = -1;
    for (int i = 0; i < eff_max; i++) {
        if (!ps.parts[(size_t)i].alive) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return false;
    const ParticleEmitter &em = ps.emitters[(size_t)ei];
    ParticleAlive pt;
    pt.alive = true;
    if (at_pos) {
        pt.px = ax;
        pt.py = ay;
    } else if (em.shape == 0) {
        double r1 = fb_prange(ps.rng, em.min[0], em.max[0], 1.0);
        double r2 = fb_prange(ps.rng, em.min[1], em.max[1], 1.0);
        if (fb_prng(ps.rng) < 0.5) r1 = -r1;
        if (fb_prng(ps.rng) < 0.5) r2 = -r2;
        pt.px = em.origin[0] + r1 * em.directions[0];
        pt.py = em.origin[1] + r2 * em.directions[1];
    } else {
        double ang = fb_prng(ps.rng) * 6.28318530717958647692;
        double rad = fb_prange(ps.rng, em.min[0], em.max[0], 1.0);
        pt.px = em.origin[0] + std::cos(ang) * rad * em.directions[0];
        pt.py = em.origin[1] + std::sin(ang) * rad * em.directions[1];
        if (em.speed_max > 0.0) {
            double sp = fb_prange(ps.rng, em.speed_min, em.speed_max, 1.0) * ov.speed;
            pt.vx += std::cos(ang) * sp;
            pt.vy += std::sin(ang) * sp;
        }
    }
    pt.vx += fb_prange(ps.rng, ps.spawn.velocity.lo[0], ps.spawn.velocity.hi[0], ps.spawn.velocity.exponent) * ov.speed;
    pt.vy += fb_prange(ps.rng, ps.spawn.velocity.lo[1], ps.spawn.velocity.hi[1], ps.spawn.velocity.exponent) * ov.speed;
    if (ps.spawn.has_turbulent) {
        const ParticleSpawn &sp = ps.spawn;
        double phase = fb_prange(ps.rng, sp.turb_phase[0], sp.turb_phase[1], 1.0);
        double speed = fb_prange(ps.rng, sp.turb_speed[0], sp.turb_speed[1], 1.0) * ov.speed;
        double at = ps.sim_clock * sp.turb_timescale + phase;
        double swing = fb_noise3(ps.noise_seed, at, 0.5, 0.5);
        double turn = sp.turb_offset + sp.turb_scale * 3.14159265358979323846 * swing;
        double x = sp.turb_forward[0], y = sp.turb_forward[1], z = sp.turb_forward[2];
        double len = std::sqrt(x * x + y * y + z * z);
        if (len >= 1e-6) {
            double cs = std::cos(turn), sn = std::sin(turn);
            pt.vx += (x * cs - y * sn) / len * speed;
            pt.vy += (x * sn + y * cs) / len * speed;
        }
    }
    pt.life = std::clamp(fb_prange(ps.rng, ps.spawn.life.lo, ps.spawn.life.hi, ps.spawn.life.exponent) * ov.lifetime,
                         0.001, 600.0);
    pt.age = 0.0;
    pt.size = std::max(0.0, fb_prange(ps.rng, ps.spawn.size.lo, ps.spawn.size.hi, ps.spawn.size.exponent) * ov.size);
    pt.alpha = std::clamp(fb_prange(ps.rng, ps.spawn.alpha.lo, ps.spawn.alpha.hi, ps.spawn.alpha.exponent) * ov.alpha,
                          0.0, 1.0);
    pt.r = std::clamp(fb_prange(ps.rng, ps.spawn.color.lo[0], ps.spawn.color.hi[0], ps.spawn.color.exponent) * ov.color[0], 0.0, 1.0);
    pt.g = std::clamp(fb_prange(ps.rng, ps.spawn.color.lo[1], ps.spawn.color.hi[1], ps.spawn.color.exponent) * ov.color[1], 0.0, 1.0);
    pt.b = std::clamp(fb_prange(ps.rng, ps.spawn.color.lo[2], ps.spawn.color.hi[2], ps.spawn.color.exponent) * ov.color[2], 0.0, 1.0);
    pt.rot = fb_prange(ps.rng, ps.spawn.rotation.lo, ps.spawn.rotation.hi, ps.spawn.rotation.exponent);
    pt.spin = fb_prange(ps.rng, ps.spawn.spin.lo, ps.spawn.spin.hi, ps.spawn.spin.exponent);
    if (ps.tex && !ps.tex->frames.empty())
        pt.rand_frame = (int)(fb_prng(ps.rng) * (double)ps.tex->frames.size()) % (int)ps.tex->frames.size();
    pt.seed = ps.rng;
    if (ps.renderer_kind == 2) {
        pt.hist_count = 1;
        pt.hist[0].x = pt.px;
        pt.hist[0].y = pt.py;
        pt.hist[0].t = 0.0;
    }
    ps.parts[(size_t)slot] = pt;
    /* M3.2k eventspawn children: one burst at every freshly born particle. */
    for (ParticleChild &c : ps.children)
        if (c.tie == 2 && c.sys) fb_p_event_burst(*c.sys, pt.px, pt.py);
    return true;
}

static void fb_p_event_burst(ParticleSystem &child, double px, double py) {
    for (size_t e = 0; e < child.emitters.size(); e++) {
        const int n = child.emitters[e].burst;
        for (int k = 0; k < n; k++) {
            if (!fb_p_spawn_one(child, (int)e, true, px, py)) break;
        }
    }
}

/* Splitmix64 hash pick (0..1) used by oscillators and turbulence picks. */
static double fb_phash(uint64_t seed, uint64_t which) {
    uint64_t z = seed ^ (which * 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return (double)(z >> 40) / (double)(1ull << 24);
}

static double fb_prange_hash(uint64_t seed, uint64_t which, double lo, double hi) {
    if (hi < lo) std::swap(lo, hi);
    return lo + (hi - lo) * fb_phash(seed, which);
}

static double fb_pfade(double t, const double blend[4]);

static void fb_p_reset(ParticleSystem &ps) {
    ps.started = false;
    ps.burst_done = false;
    ps.rng = 0x243f6a8885a308d3ull;
    ps.sim_time = 0.0;
    ps.sim_clock = 0.0;
    ps.script_now = 0.0;
    ps.parts.assign((size_t)std::max(0, ps.max), ParticleAlive{});
    ps.emit_acc.assign(ps.emitters.size(), 0.0);
}

static void fb_p_step(ParticleSystem &ps, double dt) {
    if (!ps.burst_done) {
        if (!ps.suppress_emission) {
            for (size_t e = 0; e < ps.emitters.size(); e++) {
                for (int k = 0; k < ps.emitters[e].burst; k++) {
                    if (!fb_p_spawn_one(ps, (int)e)) break;
                }
            }
        }
        ps.burst_done = true;
    }
    if (dt > 0.0) {
        const ParticleOv ov_step = fb_p_eval_ov(ps, ps.script_now);
        if (!ps.suppress_emission) {
            for (size_t e = 0; e < ps.emitters.size(); e++) {
                const double rate = ps.emitters[e].rate * ov_step.rate;
                if (rate <= 0.0) continue;
                ps.emit_acc[e] += rate * dt;
                int guard = 0;
                while (ps.emit_acc[e] >= 1.0 && guard < 256) {
                    ps.emit_acc[e] -= 1.0;
                    guard++;
                    if (!fb_p_spawn_one(ps, (int)e)) break;
                }
                if (ps.emit_acc[e] >= 1.0) ps.emit_acc[e] = 0.0;
            }
        }
        bool has_movement = false;
        for (const ParticleOp &op : ps.ops)
            if (op.kind == ParticleOp::Movement) has_movement = true;
        for (ParticleAlive &pt : ps.parts) {
            if (!pt.alive) continue;
            pt.age += dt;
            if (pt.age >= pt.life) {
                /* M3.2k eventdeath children: burst where the particle died. */
                for (ParticleChild &c : ps.children)
                    if (c.tie == 3 && c.sys) fb_p_event_burst(*c.sys, pt.px, pt.py);
                pt.alive = false;
                continue;
            }
            const double u = pt.life > 0.0 ? std::clamp(pt.age / pt.life, 0.0, 1.0) : 0.0;
            for (size_t oi = 0; oi < ps.ops.size(); oi++) {
                const ParticleOp &op = ps.ops[oi];
                if (op.kind == ParticleOp::Movement) {
                    pt.vx += op.gravity[0] * dt;
                    pt.vy += op.gravity[1] * dt;
                    if (op.drag > 0.0) {
                        const double damp = std::exp(-op.drag * dt);
                        pt.vx *= damp;
                        pt.vy *= damp;
                    }
                    pt.px += pt.vx * dt;
                    pt.py += pt.vy * dt;
                } else if (op.kind == ParticleOp::ControlPointAttract) {
                    /* M3.2f: pull toward control point + origin when within threshold. */
                    const ParticleControl &ctl = ps.controls[(size_t)std::clamp(op.control, 0, 7)];
                    const double tx = ctl.offset[0] + op.attract_origin[0] - pt.px;
                    const double ty = ctl.offset[1] + op.attract_origin[1] - pt.py;
                    const double tz = ctl.offset[2] + op.attract_origin[2];
                    const double dist = std::sqrt(tx * tx + ty * ty + tz * tz);
                    if (dist > 1e-3 && dist < op.attract_threshold) {
                        const double pull = op.attract_scale * fb_pfade(u, op.blend) * dt / dist;
                        pt.vx += tx * pull;
                        pt.vy += ty * pull;
                    }
                } else if (op.kind == ParticleOp::Turbulence) {
                    /* M3.2f: noise field pushes velocity each step (same per-particle picks). */
                    const double phase = fb_prange_hash(pt.seed, (uint64_t)oi * 8ull + 0ull, op.turb_phase[0], op.turb_phase[1]);
                    const double speed = fb_prange_hash(pt.seed, (uint64_t)oi * 8ull + 1ull, op.turb_speed[0], op.turb_speed[1]);
                    const double along = ps.sim_clock * op.turb_timescale + phase;
                    double push[3] = {0, 0, 0};
                    fb_noise_field(ps.noise_seed, pt.px * op.turb_scale, pt.py * op.turb_scale, along, push);
                    const double strength = speed * fb_pfade(u, op.blend) * dt;
                    pt.vx += push[0] * op.mask[0] * strength;
                    pt.vy += push[1] * op.mask[1] * strength;
                }
            }
            if (!has_movement) {
                pt.px += pt.vx * dt;
                pt.py += pt.vy * dt;
            }
            if (ps.renderer_kind == 2) {
                /* ropetrail: keep up to 32 position samples spanning ~trail_length seconds. */
                if (pt.hist_count == 0) {
                    pt.hist[0].x = pt.px;
                    pt.hist[0].y = pt.py;
                    pt.hist[0].t = 0.0;
                    pt.hist_count = 1;
                }
                const double interval = ps.trail_length > 1e-6 ? std::max(1.0 / 60.0, ps.trail_length / 31.0) : 1e9;
                const double last_t = pt.hist[pt.hist_count - 1].t;
                if (pt.age - last_t >= interval - 1e-9) {
                    if (pt.hist_count >= 32) {
                        memmove(pt.hist, pt.hist + 1, 31 * sizeof(ParticleHistSample));
                        pt.hist_count = 31;
                    }
                    pt.hist[pt.hist_count].x = pt.px;
                    pt.hist[pt.hist_count].y = pt.py;
                    pt.hist[pt.hist_count].t = pt.age;
                    pt.hist_count++;
                }
            }
        }
        /* M3.2k eventfollow children: emit their emitter rate at random living parent particles. */
        for (ParticleChild &c : ps.children) {
            if (c.tie != 1 || !c.sys) continue;
            ParticleSystem &cs = *c.sys;
            std::vector<int> alive;
            for (int i = 0; i < (int)ps.parts.size(); i++)
                if (ps.parts[(size_t)i].alive) alive.push_back(i);
            if (alive.empty()) continue;
            if (cs.emit_acc.size() != cs.emitters.size()) cs.emit_acc.assign(cs.emitters.size(), 0.0);
            for (size_t e = 0; e < cs.emitters.size(); e++) {
                const double rate = cs.emitters[e].rate;
                if (rate <= 0.0) continue;
                cs.emit_acc[e] += rate * dt * (double)alive.size();
                int guard = 0;
                while (cs.emit_acc[e] >= 1.0 && guard < 256) {
                    cs.emit_acc[e] -= 1.0;
                    guard++;
                    size_t pick = (size_t)(fb_prng(cs.rng) * (double)alive.size());
                    if (pick >= alive.size()) pick = alive.size() - 1;
                    const ParticleAlive &pp = ps.parts[(size_t)alive[pick]];
                    if (!fb_p_spawn_one(cs, (int)e, true, pp.px, pp.py)) break;
                }
                if (cs.emit_acc[e] >= 1.0) cs.emit_acc[e] = 0.0;
            }
        }
        ps.sim_clock += dt;
    }
}

static void fb_p_family_reset(ParticleSystem &ps) {
    fb_p_reset(ps);
    for (ParticleChild &c : ps.children)
        if (c.sys) fb_p_family_reset(*c.sys);
}

static void fb_p_family_step(ParticleSystem &ps, double dt) {
    fb_p_step(ps, dt);
    for (ParticleChild &c : ps.children)
        if (c.sys) fb_p_family_step(*c.sys, dt);
}

static void fb_p_set_script_now(ParticleSystem &ps, double target, const ScriptCtx *ctx = nullptr) {
    ps.script_now = target;
    ps.script_ctx = ctx;
    for (ParticleChild &c : ps.children)
        if (c.sys) fb_p_set_script_now(*c.sys, target, ctx);
}

/* Advances the deterministic simulation to scene time `target` (seconds). Steps are 1/60 s;
 * time going backwards resets and replays. Child systems step with their parent. */
static void fb_p_advance_to(ParticleSystem &ps, double target, const ScriptCtx *ctx = nullptr) {
    if (!std::isfinite(target) || target < 0.0) target = 0.0;
    fb_p_set_script_now(ps, target, ctx);
    const double step = 1.0 / 60.0;
    if (!ps.started || target < ps.sim_time - 1e-9) {
        fb_p_family_reset(ps);
        int warm = (int)std::ceil(ps.warmup / step);
        for (int i = 0; i < warm; i++) fb_p_family_step(ps, step);
        ps.started = true;
        ps.sim_time = 0.0;
    }
    double todo = target - ps.sim_time;
    if (todo <= 1e-9) return;
    /* ponytail: a jump longer than 4 s resyncs with 2 s of history instead of replaying it. */
    if (todo > 4.0) {
        fb_p_family_reset(ps);
        int warm = (int)std::ceil(ps.warmup / step);
        for (int i = 0; i < warm; i++) fb_p_family_step(ps, step);
        ps.started = true;
        ps.sim_time = target - 2.0;
        todo = 2.0;
    }
    int steps = std::clamp((int)std::ceil(todo / step), 1, 480);
    const double dt = todo / steps;
    for (int i = 0; i < steps; i++) fb_p_family_step(ps, dt);
    ps.sim_time = target;
}

/* M3.2k: child frame relative to its parent's local frame (static: origin/scale/angles.z;
 * event-tied children: translation only). */
static Mat2 fb_p_child_xf(const ParticleChild &c, const Mat2 &parent_xf) {
    if (c.tie == 0) {
        Mat2 L;
        const double cs = std::cos(c.angles[2]), sn = std::sin(c.angles[2]);
        L.a = cs * c.scale[0];
        L.b = -sn * c.scale[1];
        L.c = sn * c.scale[0];
        L.d = cs * c.scale[1];
        L.tx = c.origin[0];
        L.ty = c.origin[1];
        return fb_mat_mul(parent_xf, L);
    }
    Mat2 X = parent_xf;
    X.tx += c.origin[0];
    X.ty += c.origin[1];
    return X;
}

struct ParticleLook {
    double size = 1.0, len = 1.0, alpha = 1.0, r = 1.0, g = 1.0, b = 1.0, rot = 0.0;
    double dx = 0.0, dy = 0.0; /* M3.2e oscillateposition displacement (layer units) */
    int frame = 0;
};

/* M3.2e: deterministic per-particle oscillator blend envelope. */
static double fb_pfade(double t, const double blend[4]) {
    auto rise = [&](double from, double to) {
        if (to - from < 1e-6) return t >= from ? 1.0 : 0.0;
        return std::clamp((t - from) / (to - from), 0.0, 1.0);
    };
    double out = blend[2] >= 1.0 ? 1.0 : 1.0 - rise(blend[2], blend[3]);
    return rise(blend[0], blend[1]) * out;
}

static void fb_p_look(const ParticleSystem &ps, const ParticleAlive &pt, ParticleLook &out) {
    const double u = pt.life > 0.0 ? std::clamp(pt.age / pt.life, 0.0, 1.0) : 0.0;
    out.size = pt.size;
    out.len = pt.size;
    out.alpha = pt.alpha;
    out.r = pt.r;
    out.g = pt.g;
    out.b = pt.b;
    out.rot = pt.rot + pt.spin * pt.age;
    out.dx = 0.0;
    out.dy = 0.0;
    constexpr double kTau = 6.28318530717958647692;
    for (size_t oi = 0; oi < ps.ops.size(); oi++) {
        const ParticleOp &op = ps.ops[oi];
        auto pick = [&](const double *range, uint64_t which) {
            return range[0] + (range[1] - range[0]) * fb_phash(pt.seed, (uint64_t)oi * 8ull + which);
        };
        switch (op.kind) {
        case ParticleOp::AlphaFade: {
            double fi = op.fade_in > 0.0 ? std::min(1.0, u / op.fade_in) : 1.0;
            double fo = op.fade_out > 0.0 ? std::min(1.0, (1.0 - u) / op.fade_out) : 1.0;
            out.alpha *= fi * fo;
            break;
        }
        case ParticleOp::SizeChange: {
            double t = op.t1 > op.t0 ? std::clamp((u - op.t0) / (op.t1 - op.t0), 0.0, 1.0)
                                     : (u >= op.t0 ? 1.0 : 0.0);
            out.size *= op.start + (op.end - op.start) * t;
            break;
        }
        case ParticleOp::AlphaChange: {
            double t = op.t1 > op.t0 ? std::clamp((u - op.t0) / (op.t1 - op.t0), 0.0, 1.0)
                                     : (u >= op.t0 ? 1.0 : 0.0);
            out.alpha *= op.start + (op.end - op.start) * t;
            break;
        }
        case ParticleOp::ColorChange: {
            double t = op.t1 > op.t0 ? std::clamp((u - op.t0) / (op.t1 - op.t0), 0.0, 1.0)
                                     : (u >= op.t0 ? 1.0 : 0.0);
            out.r *= op.start3[0] + (op.end3[0] - op.start3[0]) * t;
            out.g *= op.start3[1] + (op.end3[1] - op.start3[1]) * t;
            out.b *= op.start3[2] + (op.end3[2] - op.start3[2]) * t;
            break;
        }
        case ParticleOp::OscillateAlpha:
        case ParticleOp::OscillateSize: {
            /* frequency and phase picked per particle; value swings between the scale bounds,
             * then blends from 1 toward that value over the blend envelope. */
            double freq = pick(op.frequency, 0);
            double phase = pick(op.phase, 1);
            double sw = std::sin(kTau * freq * u + phase);
            double val = op.osc_scale[0] + (op.osc_scale[1] - op.osc_scale[0]) * (0.5 + 0.5 * sw);
            double weight = fb_pfade(u, op.blend);
            val = 1.0 + (val - 1.0) * weight;
            if (op.kind == ParticleOp::OscillateAlpha) out.alpha *= val;
            else out.size *= val;
            break;
        }
        case ParticleOp::OscillatePlace: {
            /* displacement = mask * reach * (swing(u)*fade(u) - swing(0)*fade(0)) per axis;
             * everything random is picked per particle (reach = scale pick slot 6). */
            double reach = pick(op.osc_scale, 6);
            for (int axis = 0; axis < 2; axis++) {
                uint64_t which = (uint64_t)(2 * axis);
                double freq = pick(op.frequency, which);
                double phase = pick(op.phase, which + 1);
                auto offset = [&](double tt) {
                    return op.mask[axis] * reach * std::sin(kTau * freq * tt + phase) * fb_pfade(tt, op.blend);
                };
                double delta = offset(u) - offset(0.0);
                if (axis == 0) out.dx += delta;
                else out.dy += delta;
            }
            break;
        }
        default: break;
        }
    }
    out.alpha = std::clamp(out.alpha, 0.0, 1.0);
    out.r = std::clamp(out.r * ps.overbright, 0.0, 1.0);
    out.g = std::clamp(out.g * ps.overbright, 0.0, 1.0);
    out.b = std::clamp(out.b * ps.overbright, 0.0, 1.0);
    /* M3.2g spritetrail: stretch along the velocity by length*speed, clamped to
     * [minlength, maxlength] * particle size; the quad's local +v axis follows motion. */
    out.len = out.size;
    if (ps.renderer_kind == 1 && out.size > 0.0) {
        const double speed = std::hypot(pt.vx, pt.vy);
        if (speed > 1e-9) {
            out.rot = std::atan2(-pt.vx, pt.vy);
            const double lo = ps.trail_min * out.size;
            const double hi = std::max(lo, ps.trail_max * out.size);
            out.len = std::clamp(speed * ps.trail_length, lo, hi);
        }
    }
    out.frame = 0;
    if (ps.tex && !ps.tex->frames.empty()) {
        int n = (int)ps.tex->frames.size();
        if (ps.animation_random) {
            out.frame = std::clamp(pt.rand_frame, 0, n - 1);
        } else {
            int f = (int)std::floor(u * ps.sequence_mult * (double)n);
            out.frame = ((f % n) + n) % n;
        }
    }
}

/* ---------------- M3.2a text layers (Win32 GDI raster -> RGBA texture) ---------------- */

/* Text is rasterized at 4x the scene-unit size (point size is treated as scene units, so a
 * 10-unit glyph gets a 40 px bitmap) and the layer's quad uses the 1x logical size. */
constexpr double kTextSupersample = 4.0;

static std::wstring fb_utf16(const std::string &s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

/* Rasterizes UTF-8 text into a white RGBA bitmap whose alpha is glyph coverage. Text is
 * drawn black on white into a top-down 32-bit DIB with grayscale antialiasing, then
 * alpha = 255 - luminance. `font` is a VFS font file (fonts/*.ttf/.otf, registered privately
 * with AddFontMemResourceEx) or a system face name. `alignment` left|center|right aligns
 * lines horizontally. point size is treated as pixel height (clamped 4..512). */
static bool fb_raster_text(const std::string &text, const std::string &font, double pointsize,
                           const std::string &alignment, const Vfs &vfs, Texture &out, std::string &err) {
    std::wstring wtext = fb_utf16(text);
    if (wtext.empty()) wtext = L" ";
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) {
        err = "CreateCompatibleDC failed";
        return false;
    }
    HANDLE font_res = nullptr;
    std::string face = font.empty() ? "Segoe UI" : font;
    bool is_file = face.find('/') != std::string::npos || face.find('\\') != std::string::npos;
    std::string low = face;
    for (char &ch : low) ch = (char)std::tolower((unsigned char)ch);
    if (low.size() > 4 && (low.substr(low.size() - 4) == ".ttf" || low.substr(low.size() - 4) == ".otf"))
        is_file = true;
    if (is_file) {
        std::vector<uint8_t> fbytes;
        std::string ferr;
        if (fb_vfs_read(vfs, face, fbytes, ferr) && !fbytes.empty() && fbytes.size() < 64u * 1024 * 1024) {
            DWORD num = 0;
            font_res = AddFontMemResourceEx(fbytes.data(), (DWORD)fbytes.size(), nullptr, &num);
        }
        size_t sl = face.find_last_of("/\\");
        face = sl != std::string::npos ? face.substr(sl + 1) : face;
        size_t dot = face.find_last_of('.');
        if (dot != std::string::npos) face = face.substr(0, dot);
    }
    const int px = (int)std::lround(std::clamp(pointsize <= 0.0 ? 32.0 : pointsize, 4.0, 512.0) * kTextSupersample);
    std::wstring wface = fb_utf16(face);
    HFONT font_h = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                               wface.empty() ? L"Segoe UI" : wface.c_str());
    if (!font_h) {
        DeleteDC(dc);
        if (font_res) RemoveFontMemResourceEx(font_res);
        err = "CreateFontW failed";
        return false;
    }
    HGDIOBJ old_font = SelectObject(dc, font_h);
    std::vector<std::wstring> lines;
    size_t start = 0;
    for (size_t i = 0; i <= wtext.size(); i++) {
        if (i == wtext.size() || wtext[i] == L'\n') {
            size_t e = i;
            if (e > start && wtext[e - 1] == L'\r') e--;
            lines.push_back(wtext.substr(start, e - start));
            start = i + 1;
        }
    }
    if (lines.empty()) lines.push_back(L" ");
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    int line_h = (int)tm.tmHeight + (int)tm.tmExternalLeading;
    if (line_h <= 0) line_h = px + 2;
    int max_w = 1;
    std::vector<int> line_w;
    for (const auto &ln : lines) {
        SIZE sz = {0, 0};
        if (!ln.empty()) GetTextExtentPoint32W(dc, ln.c_str(), (int)ln.size(), &sz);
        line_w.push_back((int)sz.cx);
        max_w = std::max(max_w, (int)sz.cx);
    }
    const int pad = 2;
    int bw = max_w + pad * 2, bh = line_h * (int)lines.size() + pad * 2;
    if (bw > 8192 || bh > 8192) {
        SelectObject(dc, old_font);
        DeleteObject(font_h);
        DeleteDC(dc);
        if (font_res) RemoveFontMemResourceEx(font_res);
        err = "text bitmap too large";
        return false;
    }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HDC memdc = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateDIBSection(memdc ? memdc : dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!memdc || !bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        if (memdc) DeleteDC(memdc);
        SelectObject(dc, old_font);
        DeleteObject(font_h);
        DeleteDC(dc);
        if (font_res) RemoveFontMemResourceEx(font_res);
        err = "CreateDIBSection failed";
        return false;
    }
    HGDIOBJ old_bmp = SelectObject(memdc, bmp);
    memset(bits, 0xFF, (size_t)bw * (size_t)bh * 4);
    SelectObject(memdc, font_h);
    SetBkMode(memdc, TRANSPARENT);
    SetTextColor(memdc, RGB(0, 0, 0));
    std::string al = alignment;
    for (char &ch : al) ch = (char)std::tolower((unsigned char)ch);
    int align_mode = 1; /* center */
    if (al == "left") align_mode = 0;
    else if (al == "right") align_mode = 2;
    for (size_t i = 0; i < lines.size(); i++) {
        int lw = line_w[i];
        int x = pad;
        if (align_mode == 1) x = pad + (max_w - lw) / 2;
        else if (align_mode == 2) x = pad + (max_w - lw);
        int y = pad + (int)i * line_h;
        RECT rc = {x, y, bw - pad, y + line_h};
        DrawTextW(memdc, lines[i].c_str(), (int)lines[i].size(), &rc, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }
    GdiFlush();
    out.w = bw;
    out.h = bh;
    out.nearest = false;
    out.extra.clear();
    out.frames.clear();
    out.rgba.assign((size_t)bw * (size_t)bh * 4, 0);
    const uint8_t *src = (const uint8_t *)bits;
    for (size_t i = 0; i < (size_t)bw * (size_t)bh; i++) {
        unsigned lum = (src[i * 4 + 0] * 77u + src[i * 4 + 1] * 150u + src[i * 4 + 2] * 29u) >> 8;
        unsigned a = 255u - std::min(255u, lum);
        out.rgba[i * 4 + 0] = 255;
        out.rgba[i * 4 + 1] = 255;
        out.rgba[i * 4 + 2] = 255;
        out.rgba[i * 4 + 3] = (uint8_t)a;
    }
    SelectObject(memdc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(memdc);
    SelectObject(dc, old_font);
    DeleteObject(font_h);
    DeleteDC(dc);
    if (font_res) RemoveFontMemResourceEx(font_res);
    return true;
}

/* M3.2s: parses model JSON "statemachines" (states/targets/transitions/blendparameters/
 * blendanimations) into the puppet mesh, validating state/target/clip/parameter references. */
static void fb_parse_statemachines(const Json *sms, const std::string &label, PuppetMesh &pm, Diag &diag) {
    if (!sms || sms->type != Json::Obj) return;
    for (const auto &kv : sms->o) {
        const Json &sj = kv.second;
        const std::string where = label + ": statemachine '" + kv.first + "'";
        if (sj.type != Json::Obj) {
            diag.add("%s skipped (not an object)", where.c_str());
            continue;
        }
        SmDef sm;
        sm.name = kv.first;
        if (sj.get("initial")) fb_json_str(sj.get("initial"), sm.initial);
        if (const Json *bps = sj.get("blendparameters"); bps && bps->type == Json::Arr) {
            for (const Json &pj : bps->a) {
                if (pj.type != Json::Obj) continue;
                SmParameter p;
                if (!pj.get("name") || !fb_json_str(pj.get("name"), p.name) || p.name.empty()) continue;
                (void)fb_json_num(pj.get("min"), p.min);
                (void)fb_json_num(pj.get("max"), p.max);
                (void)fb_json_num(pj.get("default"), p.def);
                if (!(p.max >= p.min)) std::swap(p.min, p.max);
                if (!std::isfinite(p.min) || !std::isfinite(p.max) || !std::isfinite(p.def)) continue;
                p.def = std::clamp(p.def, p.min, p.max);
                sm.params.push_back(p);
            }
        }
        if (const Json *bas = sj.get("blendanimations"); bas && bas->type == Json::Obj) {
            for (const auto &bkv : bas->o) {
                if (bkv.second.type != Json::Obj) continue;
                SmBlendAnim ba;
                fb_json_str(bkv.second.get("parameter"), ba.parameter);
                if (const Json *smp = bkv.second.get("samples"); smp && smp->type == Json::Arr) {
                    for (const Json &sj2 : smp->a) {
                        if (sj2.type != Json::Obj) continue;
                        SmSample s;
                        double id = 0.0, th = 0.0;
                        if (!sj2.get("animation") || !fb_json_num(sj2.get("animation"), id) || id < 0.0 ||
                            id > 4294967295.0)
                            continue;
                        (void)fb_json_num(sj2.get("threshold"), th);
                        if (!std::isfinite(th)) continue;
                        s.animation = (uint32_t)std::llround(id);
                        s.threshold = th;
                        ba.samples.push_back(s);
                    }
                }
                sm.blends[bkv.first] = std::move(ba);
            }
        }
        if (const Json *sts = sj.get("states"); sts && sts->type == Json::Arr) {
            for (const Json &obj : sts->a) {
                if (obj.type != Json::Obj) continue;
                SmState st;
                if (!obj.get("name") || !fb_json_str(obj.get("name"), st.name) || st.name.empty()) continue;
                if (obj.get("blend")) fb_json_str(obj.get("blend"), st.blend);
                double n = 0.0;
                if (obj.get("animation") && fb_json_num(obj.get("animation"), n) && n >= 0.0 &&
                    n <= 4294967295.0)
                    st.animation = (uint32_t)std::llround(n);
                if (obj.get("loop")) {
                    bool b = true;
                    if (fb_json_bool(obj.get("loop"), b)) st.loop = b;
                }
                if (obj.get("rate")) {
                    double r = 1.0;
                    if (fb_json_num(obj.get("rate"), r) && std::isfinite(r) && r > 0.0) st.rate = r;
                }
                sm.states.push_back(st);
            }
        }
        if (const Json *tgs = sj.get("targets"); tgs && tgs->type == Json::Arr) {
            for (const Json &tj : tgs->a) {
                if (tj.type != Json::Obj) continue;
                SmTarget tg;
                if (fb_json_str(tj.get("name"), tg.name) && fb_json_str(tj.get("entry"), tg.entry))
                    sm.targets.push_back(tg);
            }
        }
        if (const Json *trs = sj.get("transitions"); trs && trs->type == Json::Arr) {
            for (const Json &tj : trs->a) {
                if (tj.type != Json::Obj) continue;
                SmTransition tr;
                if (!fb_json_str(tj.get("from"), tr.from) || !fb_json_str(tj.get("to"), tr.to) ||
                    !fb_json_str(tj.get("on"), tr.on))
                    continue;
                double b = 0.0;
                if (fb_json_num(tj.get("blend"), b) && std::isfinite(b)) tr.blend = std::clamp(b, 0.0, 10.0);
                sm.transitions.push_back(tr);
            }
        }
        std::string why;
        if (sm.states.empty()) {
            why = "no states";
        } else if (sm.targets.empty()) {
            why = "no targets";
        } else {
            bool init_ok = false;
            std::string init_entry;
            for (const SmTarget &tg : sm.targets)
                if (tg.name == sm.initial) {
                    init_ok = true;
                    init_entry = tg.entry;
                }
            if (!init_ok) why = "initial target '" + sm.initial + "' not found";
            else if (!fb_sm_state(sm, init_entry)) why = "initial entry state '" + init_entry + "' not found";
        }
        if (why.empty()) {
            for (const SmTarget &tg : sm.targets)
                if (!fb_sm_state(sm, tg.entry)) {
                    why = "target '" + tg.name + "' entry state not found";
                    break;
                }
        }
        if (why.empty()) {
            for (const SmTransition &tr : sm.transitions) {
                if (!fb_sm_state(sm, tr.from) || !fb_sm_state(sm, tr.to)) {
                    why = "transition state not found";
                    break;
                }
                if (tr.on != "complete") {
                    bool tok = false;
                    for (const SmTarget &tg : sm.targets)
                        if (tg.name == tr.on) {
                            tok = true;
                            break;
                        }
                    if (!tok) {
                        why = "transition target '" + tr.on + "' not found";
                        break;
                    }
                }
            }
        }
        if (why.empty()) {
            for (const SmState &st : sm.states) {
                if (!st.blend.empty()) {
                    auto bit = sm.blends.find(st.blend);
                    if (bit == sm.blends.end()) {
                        why = "state '" + st.name + "' blend animation not found";
                        break;
                    }
                    if (!fb_sm_param(sm, bit->second.parameter)) {
                        why = "blend parameter '" + bit->second.parameter + "' not found";
                        break;
                    }
                    if (bit->second.samples.empty()) {
                        why = "blend animation has no samples";
                        break;
                    }
                    for (const SmSample &smp : bit->second.samples) {
                        if (!fb_sm_clip(pm, smp.animation)) {
                            why = "blend sample clip missing";
                            break;
                        }
                    }
                    if (!why.empty()) break;
                } else if (!fb_sm_clip(pm, st.animation)) {
                    why = "state '" + st.name + "' clip missing";
                    break;
                }
            }
        }
        if (!why.empty()) {
            diag.add("%s skipped (%s)", where.c_str(), why.c_str());
            continue;
        }
        pm.state_machines[sm.name] = std::move(sm);
    }
}

/* Minimal material loader for puppet channel submeshes: pass 0 textures[0] -> texture. */
static std::shared_ptr<Texture> fb_load_material_first_texture(const Vfs &vfs, TexCache &cache,
                                                               const std::string &mat_path, const std::string &label,
                                                               Diag &diag) {
    std::vector<uint8_t> mb;
    std::string err;
    if (!fb_vfs_read(vfs, mat_path, mb, err)) {
        diag.add("%s: %s", label.c_str(), err.c_str());
        return nullptr;
    }
    Json mj;
    std::string jerr;
    if (!fb_parse_json(mb.data(), mb.size(), mj, jerr) || mj.type != Json::Obj) {
        diag.add("%s: channel material '%s' is not valid JSON (%s)", label.c_str(), mat_path.c_str(), jerr.c_str());
        return nullptr;
    }
    const Json *passes = mj.get("passes");
    if (!passes || passes->type != Json::Arr || passes->a.empty() || passes->a[0].type != Json::Obj) {
        diag.add("%s: channel material '%s' has no passes", label.c_str(), mat_path.c_str());
        return nullptr;
    }
    std::string tex_raw;
    const Json *textures = passes->a[0].get("textures");
    if (textures && textures->type == Json::Arr && !textures->a.empty()) {
        const Json *t0 = fb_dyn_value(&textures->a[0]);
        if (t0 && t0->type == Json::Str) tex_raw = t0->s;
    }
    if (tex_raw.empty()) {
        diag.add("%s: channel material '%s' has no texture in passes[0].textures[0]", label.c_str(), mat_path.c_str());
        return nullptr;
    }
    std::string terr;
    std::shared_ptr<Texture> tex = fb_load_texture(cache, tex_raw, mat_path, terr);
    if (!tex) {
        diag.add("%s: %s", label.c_str(), terr.c_str());
        return nullptr;
    }
    return tex;
}

static int32_t fb_open_scene(const std::string &dir, FbScene &sc, Diag &diag) {
    Vfs vfs;
    int err_code = 0;
    if (!fb_vfs_open(dir, vfs, diag, err_code)) return err_code;
    fb_load_user_props(dir, sc.user_props);
    sc.ls_path = fb_scene_storage_path(dir);

    std::vector<uint8_t> scene_bytes;
    std::string rerr;
    if (!fb_vfs_read(vfs, "scene.json", scene_bytes, rerr)) {
        diag.add("scene.json not found in project (%s)", rerr.c_str());
        return -3;
    }
    Json root;
    std::string jerr;
    if (!fb_parse_json(scene_bytes.data(), scene_bytes.size(), root, jerr)) {
        diag.add("scene.json: invalid JSON (%s)", jerr.c_str());
        return -4;
    }
    if (root.type != Json::Obj) {
        diag.add("scene.json: top-level value is not an object");
        return -4;
    }

    /* general: projection + clear color + camera parallax */
    double ortho_w = 1920.0, ortho_h = 1080.0;
    double clear_r = 0.0, clear_g = 0.0, clear_b = 0.0;
    double cam_amount = kDefaultCameraParallaxAmount;
    double cam_delay = kDefaultCameraParallaxDelay;
    double cam_mouse = kDefaultCameraParallaxMouseInfluence;
    if (const Json *general = root.get("general")) {
        if (general->type == Json::Obj) {
            if (const Json *op = general->get("orthogonalprojection")) {
                if (op->type == Json::Obj) {
                    double wv = 0, hv = 0;
                    bool okw = op->get("width") && fb_json_num(op->get("width"), wv);
                    bool okh = op->get("height") && fb_json_num(op->get("height"), hv);
                    if (okw && okh && wv > 0 && hv > 0 && wv <= 65536 && hv <= 65536) {
                        ortho_w = wv;
                        ortho_h = hv;
                    } else {
                        diag.add("general.orthogonalprojection is invalid; using 1920x1080");
                    }
                }
            }
            const Json *cc = general->get("clearcolor");
            if (cc) {
                double c[3] = {0, 0, 0};
                double t[3] = {0, 0, 0};
                int n = fb_json_vec(cc, t, 3);
                if (n > 0) {
                    for (int k = 0; k < 3 && k < n; k++) c[k] = t[k];
                    clear_r = std::clamp(c[0], 0.0, 1.0);
                    clear_g = std::clamp(c[1], 0.0, 1.0);
                    clear_b = std::clamp(c[2], 0.0, 1.0);
                }
            }
            double cv = 0;
            if (general->get("cameraparallaxamount") && fb_json_num(general->get("cameraparallaxamount"), cv))
                cam_amount = std::clamp(cv, 0.0, kMaxCameraParallaxScale);
            if (general->get("cameraparallaxdelay") && fb_json_num(general->get("cameraparallaxdelay"), cv))
                cam_delay = std::clamp(cv, 0.0, kMaxCameraParallaxDelay);
            if (general->get("cameraparallaxmouseinfluence") &&
                fb_json_num(general->get("cameraparallaxmouseinfluence"), cv))
                cam_mouse = std::clamp(cv, 0.0, kMaxCameraParallaxScale);
        }
    }
    const double ortho_w_orig = ortho_w, ortho_h_orig = ortho_h;
    sc.ortho_w = ortho_w_orig;
    sc.ortho_h = ortho_h_orig;
    sc.clear_r = clear_r;
    sc.clear_g = clear_g;
    sc.clear_b = clear_b;
    sc.cam_amount = cam_amount;
    sc.cam_delay = cam_delay;
    sc.cam_mouse = cam_mouse;

    std::vector<Layer> layers;
    std::vector<std::string> unsupported_fx;
    int unsupported_fx_n = 0;
    TexCache cache;
    cache.vfs = &vfs;

    const Json *objects = root.get("objects");
    if (objects && objects->type == Json::Arr) {
        for (size_t i = 0; i < objects->a.size(); i++) {
            const Json &obj = objects->a[i];
            if (obj.type != Json::Obj) {
                diag.add("objects[%zu]: not an object; skipped", i);
                continue;
            }
            std::string name;
            fb_json_str(obj.get("name"), name);
            std::string label = "objects[" + std::to_string(i) + "]";
            if (!name.empty()) {
                std::string shortname = name;
                if (shortname.size() > 40) shortname.resize(40);
                label += " (" + shortname + ")";
            }
            const Json *vis_prop = obj.get("visible");
            bool visible = true;
            if (vis_prop) {
                bool vb = true;
                if (fb_json_bool(vis_prop, vb)) visible = vb;
            }
            const bool visible_script = fb_prop_script_src(vis_prop) != nullptr;
            if (!visible && !visible_script) continue;

            double alpha = 1.0;
            if (obj.get("alpha")) {
                double a = 1.0;
                if (fb_json_num(obj.get("alpha"), a)) alpha = a;
            }
            alpha = std::clamp(alpha, 0.0, 1.0);
            if (alpha <= 0.0 && fb_prop_script_src(obj.get("alpha")) == nullptr) continue;

            double color[3] = {1, 1, 1};
            fb_parse_color(obj.get("color"), color);
            double brightness = 1.0;
            if (obj.get("brightness")) {
                double b = 1.0;
                if (fb_json_num(obj.get("brightness"), b)) brightness = b;
            }
            for (int k = 0; k < 3; k++) color[k] = std::clamp(color[k], 0.0, 1.0);

            double origin[3] = {0, 0, 0}, size[3] = {0, 0, 0}, scale[3] = {1, 1, 1}, angles[3] = {0, 0, 0};
            bool has_size = false;
            {
                double t[3];
                if (obj.get("origin")) {
                    for (int k = 0; k < 3; k++) t[k] = 0;
                    int n = fb_json_vec(obj.get("origin"), t, 3);
                    if (n > 0)
                        for (int k = 0; k < 3 && k < n; k++) origin[k] = t[k];
                }
                if (obj.get("size")) {
                    for (int k = 0; k < 3; k++) t[k] = 0;
                    int n = fb_json_vec(obj.get("size"), t, 3);
                    if (n > 0) {
                        has_size = true;
                        for (int k = 0; k < 3 && k < n; k++) size[k] = t[k];
                    }
                }
                if (obj.get("scale")) {
                    for (int k = 0; k < 3; k++) t[k] = 1;
                    int n = fb_json_vec(obj.get("scale"), t, 3);
                    if (n > 0)
                        for (int k = 0; k < 3 && k < n; k++) scale[k] = t[k];
                }
                if (obj.get("angles")) {
                    for (int k = 0; k < 3; k++) t[k] = 0;
                    int n = fb_json_vec(obj.get("angles"), t, 3);
                    if (n > 0)
                        for (int k = 0; k < 3 && k < n; k++) angles[k] = t[k];
                }
            }
            double parallax[2] = {0, 0};
            if (obj.get("parallaxDepth")) {
                const Json *pd = obj.get("parallaxDepth");
                double one = 0;
                if (fb_json_num(pd, one)) {
                    parallax[0] = one;
                    parallax[1] = one;
                } else {
                    double pv[2] = {0, 0};
                    int n = fb_json_vec(pd, pv, 2);
                    if (n > 0) {
                        parallax[0] = pv[0];
                        if (n > 1) parallax[1] = pv[1];
                    } else {
                        diag.add("%s: invalid parallaxDepth ignored", label.c_str());
                    }
                }
                for (int k = 0; k < 2; k++)
                    parallax[k] = std::isfinite(parallax[k]) ? std::clamp(parallax[k], -kMaxParallaxDepth, kMaxParallaxDepth) : 0.0;
            }

            /* solid: true, or a solid descriptor object with its own color/size */
            const Json *solidv = obj.get("solid");
            bool is_solid = false;
            const Json *solid_obj = nullptr;
            if (solidv) {
                if (solidv->type == Json::Obj && solidv->get("value") == nullptr) {
                    is_solid = true;
                    solid_obj = solidv;
                } else {
                    const Json *sd = fb_dyn_value(solidv);
                    if (sd && sd->type == Json::Bool) is_solid = sd->b;
                }
            }
            if (solid_obj) {
                if (!obj.get("color") && solid_obj->get("color")) fb_parse_color(solid_obj->get("color"), color);
                if (!has_size && solid_obj->get("size")) {
                    double t[3] = {0, 0, 0};
                    int n = fb_json_vec(solid_obj->get("size"), t, 3);
                    if (n > 0) {
                        has_size = true;
                        for (int k = 0; k < 3 && k < n; k++) size[k] = t[k];
                    }
                }
                for (int k = 0; k < 3; k++) color[k] = std::clamp(color[k], 0.0, 1.0);
            }

            std::string image_path, material_path, particle, light, alignment, model_path;
            if (obj.get("image")) fb_json_str(obj.get("image"), image_path);
            if (obj.get("material")) fb_json_str(obj.get("material"), material_path);
            if (obj.get("model")) fb_json_str(obj.get("model"), model_path);
            if (obj.get("particle")) fb_json_str(obj.get("particle"), particle);
            if (obj.get("light")) fb_json_str(obj.get("light"), light);
            if (obj.get("alignment")) fb_json_str(obj.get("alignment"), alignment);
            std::string attach_name;
            if (obj.get("attachment")) fb_json_str(obj.get("attachment"), attach_name);
            bool fullscreen = false;
            if (obj.get("fullscreen")) fb_json_bool(obj.get("fullscreen"), fullscreen);
            bool copybg = false;
            if (obj.get("copybackground")) fb_json_bool(obj.get("copybackground"), copybg);
            bool has_text = obj.get("text") != nullptr;
            bool text_alignment_used = false;
            const Json *soundv = obj.get("sound");
            bool has_sound = soundv && soundv->type == Json::Arr && !soundv->a.empty();
            Layer L;
            L.label = label;
            L.attach_name = attach_name;
            L.visible_default = visible;
            L.lx = origin[0];
            L.ly = origin[1];
            L.sx = scale[0];
            L.sy = scale[1];
            L.angle = angles[2]; /* WE angles are in radians */
            L.alpha = alpha;
            L.cr = color[0];
            L.cg = color[1];
            L.cb = color[2];
            L.brightness = brightness;
            L.parallax_x = parallax[0];
            L.parallax_y = parallax[1];
            if (obj.get("id")) {
                double idv = 0;
                if (fb_json_num(obj.get("id"), idv) && idv >= -2147483648.0 && idv <= 2147483647.0) {
                    L.has_id = true;
                    L.id = (long long)std::llround(idv);
                }
            }
            if (obj.get("parent")) {
                double pv = 0;
                if (fb_json_num(obj.get("parent"), pv) && pv >= -2147483648.0 && pv <= 2147483647.0) {
                    L.has_parent = true;
                    L.parent_id = (long long)std::llround(pv);
                }
            }

            bool added = false;
            double puppet_w = 0.0, puppet_h = 0.0;
            std::shared_ptr<PuppetMesh> puppet_mesh;
            if (is_solid || (fullscreen && image_path.empty() && material_path.empty())) {
                L.kind = LayerKind::Solid;
                if (has_size && size[0] > 0 && size[1] > 0) {
                    L.w = size[0];
                    L.h = size[1];
                } else if (fullscreen) {
                    L.w = ortho_w;
                    L.h = ortho_h;
                } else {
                    diag.add("%s: solid layer has no size; layer skipped", label.c_str());
                    continue;
                }
                added = true;
            } else if (!model_path.empty()) {
                /* M3.5a: 3D model object ("model": path to model JSON). */
                std::string mpath = model_path;
                std::vector<uint8_t> mbytes;
                std::string merr2;
                if (!fb_vfs_read(vfs, mpath, mbytes, merr2)) {
                    std::string m2 = model_path + ".json";
                    if (fb_vfs_read(vfs, m2, mbytes, merr2)) mpath = m2;
                    else {
                        diag.add("%s: model '%s' not found; layer skipped", label.c_str(), model_path.c_str());
                        continue;
                    }
                }
                std::shared_ptr<Model3D> m3;
                if (!fb_load_model3d(vfs, mbytes, mpath, cache, m3, merr2)) {
                    diag.add("%s: model '%s' skipped (%s)", label.c_str(), mpath.c_str(), merr2.c_str());
                    continue;
                }
                L.kind = LayerKind::Model;
                L.model3d = m3;
                L.w = 1.0;
                L.h = 1.0;
                L.m3_pos[0] = origin[0];
                L.m3_pos[1] = origin[1];
                L.m3_pos[2] = origin[2];
                L.m3_scale[0] = scale[0];
                L.m3_scale[1] = scale[1];
                L.m3_scale[2] = scale[2];
                L.m3_rot[0] = angles[0];
                L.m3_rot[1] = angles[1];
                L.m3_rot[2] = angles[2];
                added = true;
            } else if (!image_path.empty() || !material_path.empty()) {
                std::string mat_path = material_path;
                if (!image_path.empty()) {
                    std::string mpath = image_path;
                    if (!fb_vfs_exists(vfs, mpath)) {
                        std::string m2 = mpath + ".json";
                        if (fb_vfs_exists(vfs, m2)) mpath = m2;
                    }
                    std::vector<uint8_t> mbytes;
                    std::string merr;
                    if (!fb_vfs_read(vfs, mpath, mbytes, merr)) {
                        diag.add("%s: %s; layer skipped", label.c_str(), merr.c_str());
                        continue;
                    }
                    Json mj;
                    std::string mjerr;
                    if (!fb_parse_json(mbytes.data(), mbytes.size(), mj, mjerr) || mj.type != Json::Obj) {
                        diag.add("%s: model '%s' is not valid JSON (%s); layer skipped", label.c_str(), mpath.c_str(),
                                 mjerr.c_str());
                        continue;
                    }
                    std::string mmaterial;
                    if (mj.get("material")) fb_json_str(mj.get("material"), mmaterial);
                    if (mj.get("width")) {
                        double wv = 0.0;
                        if (fb_json_num(mj.get("width"), wv) && wv > 0.0) puppet_w = wv;
                    }
                    if (mj.get("height")) {
                        double hv = 0.0;
                        if (fb_json_num(mj.get("height"), hv) && hv > 0.0) puppet_h = hv;
                    }
                    if (mj.get("puppet")) {
                        std::string pup;
                        if (!fb_json_str(mj.get("puppet"), pup) || pup.empty()) {
                            diag.add("%s: model '%s' has an invalid puppet path; layer skipped", label.c_str(),
                                     mpath.c_str());
                            continue;
                        }
                        std::vector<uint8_t> pbytes;
                        std::string perr;
                        if (!fb_vfs_read(vfs, pup, pbytes, perr)) {
                            diag.add("%s: %s; layer skipped", label.c_str(), perr.c_str());
                            continue;
                        }
                        puppet_mesh = std::make_shared<PuppetMesh>();
                        if (!fb_mdl_parse(pbytes.data(), pbytes.size(), label, *puppet_mesh, diag)) {
                            puppet_mesh.reset();
                            continue;
                        }
                        fb_parse_statemachines(mj.get("statemachines"), label, *puppet_mesh, diag);
                        if (mmaterial.empty()) mmaterial = puppet_mesh->material;
                    }
                    if (mmaterial.empty()) {
                        diag.add("%s: model '%s' has no material; layer skipped", label.c_str(), mpath.c_str());
                        continue;
                    }
                    mat_path = mmaterial;
                }
                std::vector<uint8_t> matbytes;
                std::string materr;
                if (!fb_vfs_read(vfs, mat_path, matbytes, materr)) {
                    diag.add("%s: %s; layer skipped", label.c_str(), materr.c_str());
                    continue;
                }
                Json matj;
                std::string mjerr;
                if (!fb_parse_json(matbytes.data(), matbytes.size(), matj, mjerr) || matj.type != Json::Obj) {
                    diag.add("%s: material '%s' is not valid JSON (%s); layer skipped", label.c_str(), mat_path.c_str(),
                             mjerr.c_str());
                    continue;
                }
                const Json *passes = matj.get("passes");
                if (!passes || passes->type != Json::Arr || passes->a.empty() || passes->a[0].type != Json::Obj) {
                    diag.add("%s: material '%s' has no passes; layer skipped", label.c_str(), mat_path.c_str());
                    continue;
                }
                const Json &pass0 = passes->a[0];
                if (passes->a.size() > 1)
                    diag.add("%s: material '%s' has %zu passes; only pass 0 is rendered", label.c_str(), mat_path.c_str(),
                             passes->a.size());
                std::string tex_raw;
                const Json *textures = pass0.get("textures");
                if (textures && textures->type == Json::Arr && !textures->a.empty()) {
                    const Json *t0 = fb_dyn_value(&textures->a[0]);
                    if (t0 && t0->type == Json::Str) tex_raw = t0->s;
                }
                if (tex_raw.empty()) {
                    diag.add("%s: material '%s' has no texture in passes[0].textures[0]; layer skipped", label.c_str(),
                             mat_path.c_str());
                    continue;
                }
                if (tex_raw.rfind("_rt_", 0) == 0) {
                    diag.add("%s: render-target texture '%s' is unsupported; layer skipped", label.c_str(), tex_raw.c_str());
                    continue;
                }
                std::string shader;
                if (pass0.get("shader")) fb_json_str(pass0.get("shader"), shader);
                if (!shader.empty() && shader.rfind("genericimage", 0) != 0)
                    diag.add("%s: shader '%s' close_toimated as a plain image", label.c_str(), shader.c_str());
                std::string blending;
                if (pass0.get("blending")) fb_json_str(pass0.get("blending"), blending);
                if (!blending.empty() && blending != "normal" && blending != "translucent" && blending != "opaque" &&
                    blending != "premultiplied" && blending != "premultipliedalpha" && blending != "alpha")
                    diag.add("%s: blending '%s' rendered as normal alpha blend", label.c_str(), blending.c_str());
                bool spritesheet_combo = false;
                if (const Json *combos = pass0.get("combos"); combos && combos->type == Json::Obj) {
                    for (const auto &kv : combos->o) {
                        std::string lk = kv.first;
                        for (char &ch : lk) ch = (char)std::tolower((unsigned char)ch);
                        if (lk == "spritesheet") {
                            bool on = false;
                            if (fb_json_bool(&kv.second, on)) spritesheet_combo = on;
                        }
                    }
                }
                std::string terr;
                std::shared_ptr<Texture> tex = fb_load_texture(cache, tex_raw, mat_path, terr);
                if (!tex) {
                    diag.add("%s: %s; layer skipped", label.c_str(), terr.c_str());
                    continue;
                }
                if (!tex->frames.empty()) {
                    if (spritesheet_combo) {
                        L.sprite = true;
                    } else {
                        diag.add("%s: texture has %zu sprite frames but SPRITESHEET combo is not enabled; showing image 0",
                                 label.c_str(), tex->frames.size());
                    }
                }
                L.tex = tex;
                if (puppet_mesh) {
                    L.kind = LayerKind::Puppet;
                    L.puppet = puppet_mesh;
                    L.sprite = false;
                    for (PuppetChannelMesh &ch : L.puppet->channels) {
                        if (ch.tex || ch.material.empty()) continue;
                        ch.tex = fb_load_material_first_texture(vfs, cache, ch.material, label, diag);
                    }
                    if (has_size && size[0] > 0 && size[1] > 0) {
                        L.w = size[0];
                        L.h = size[1];
                    } else if (puppet_w > 0.0 && puppet_h > 0.0) {
                        L.w = puppet_w;
                        L.h = puppet_h;
                    } else {
                        L.w = (double)tex->w;
                        L.h = (double)tex->h;
                    }
                    added = true;
                } else {
                    L.kind = LayerKind::Image;
                    if (has_size && size[0] > 0 && size[1] > 0) {
                        L.w = size[0];
                        L.h = size[1];
                    } else {
                        L.w = (double)tex->w;
                        L.h = (double)tex->h;
                    }
                    added = true;
                }
            } else if (copybg) {
                diag.add("%s: copybackground layer skipped (unsupported)", label.c_str());
            } else if (!particle.empty()) {
                std::shared_ptr<ParticleSystem> ps;
                if (!fb_p_parse(vfs, cache, &obj, label, ps, diag)) continue;
                L.kind = LayerKind::Particle;
                L.particle = ps;
                L.w = 1.0;
                L.h = 1.0;
                added = true;
            } else if (has_text) {
                std::string text_val, font_name;
                double pointsize = 32.0;
                if (!obj.get("text") || !fb_json_str(obj.get("text"), text_val)) {
                    diag.add("%s: text layer skipped (invalid text value)", label.c_str());
                    continue;
                }
                if (obj.get("font")) fb_json_str(obj.get("font"), font_name);
                if (obj.get("pointsize") && !fb_json_num(obj.get("pointsize"), pointsize)) pointsize = 32.0;
                Texture t;
                std::string terr;
                if (!fb_raster_text(text_val, font_name, pointsize, alignment, vfs, t, terr)) {
                    diag.add("%s: text layer skipped (%s)", label.c_str(), terr.c_str());
                    continue;
                }
                auto tptr = std::make_shared<Texture>(std::move(t));
                L.kind = LayerKind::Image;
                L.tex = tptr;
                if (has_size && size[0] > 0 && size[1] > 0) {
                    L.w = size[0];
                    L.h = size[1];
                } else {
                    L.w = (double)tptr->w / kTextSupersample;
                    L.h = (double)tptr->h / kTextSupersample;
                }
                text_alignment_used = true;
                added = true;
            } else if (!light.empty()) {
                diag.add("%s: light layer skipped (unsupported)", label.c_str());
            } else if (has_sound) {
                diag.add("%s: sound layer skipped (unsupported)", label.c_str());
            } else {
                diag.add("%s: unsupported object skipped (no image/solid payload)", label.c_str());
            }
            if (!added) continue;

            if (!text_alignment_used && !alignment.empty() && alignment != "center" && alignment != "centre")
                diag.add("%s: alignment '%s' ignored (box centered)", label.c_str(), alignment.c_str());
            if (const Json *cbm = obj.get("colorBlendMode")) {
                double m = 0;
                if (fb_json_num(cbm, m) && std::fabs(m) > 1e-9)
                    diag.add("%s: colorBlendMode %g rendered as normal blending", label.c_str(), m);
            }
            if (L.w <= 0 || L.h <= 0) {
                diag.add("%s: non-positive size; layer skipped", label.c_str());
                continue;
            }
            double cs = std::cos(L.angle), sn = std::sin(L.angle);
            L.local.a = cs * L.sx;
            L.local.b = -sn * L.sy;
            L.local.c = sn * L.sx;
            L.local.d = cs * L.sy;
            L.local.tx = L.lx;
            L.local.ty = L.ly;
            if (!fb_mat_finite(L.local)) {
                diag.add("%s: non-finite transform; layer skipped", label.c_str());
                continue;
            }
            /* M3.1b timeline animations on numeric properties (base values stay in L). */
            auto parse_prop_anim = [&](const char *prop, Timeline &slot, int ncomp) {
                const Json *anim = fb_prop_animation(obj.get(prop));
                if (!anim) return;
                Timeline tl;
                if (!fb_parse_timeline(anim, label, prop, tl, diag)) return;
                for (int c = ncomp; c < 4; c++) {
                    if (!tl.ch[c].empty())
                        diag.add("%s: %s animation c%d ignored (component not rendered in 2D)", label.c_str(), prop, c);
                }
                slot = std::move(tl);
            };
            parse_prop_anim("origin", L.anim_origin, 2);
            parse_prop_anim("scale", L.anim_scale, 2);
            parse_prop_anim("angles", L.anim_angles, 1);
            parse_prop_anim("color", L.anim_color, 3);
            parse_prop_anim("alpha", L.anim_alpha, 1);
            parse_prop_anim("brightness", L.anim_brightness, 1);
            /* M3.2h property scripts (evaluated per frame after timelines). */
            auto parse_prop_script = [&](const char *prop, PropScript &slot) {
                if (!fb_prop_script_src(obj.get(prop))) return;
                (void)fb_compile_script(obj.get(prop), label, prop, slot, diag, &vfs);
            };
            parse_prop_script("origin", L.sc_origin);
            parse_prop_script("scale", L.sc_scale);
            parse_prop_script("angles", L.sc_angles);
            parse_prop_script("color", L.sc_color);
            parse_prop_script("alpha", L.sc_alpha);
            parse_prop_script("brightness", L.sc_brightness);
            parse_prop_script("visible", L.sc_visible);
            fb_parse_layer_effects(obj.get("effects"), vfs, cache, label, L, unsupported_fx, unsupported_fx_n, diag);
            if (L.kind == LayerKind::Puppet) {
                for (const LayerEffect &ef : L.effects) {
                    if (ef.kind != EffectKind::Tint && ef.kind != EffectKind::Opacity &&
                        ef.kind != EffectKind::Brightness && ef.kind != EffectKind::Hue &&
                        ef.kind != EffectKind::Saturation && ef.kind != EffectKind::Contrast &&
                        ef.kind != EffectKind::Colorize && ef.kind != EffectKind::Invert &&
                        ef.kind != EffectKind::Vibrance && ef.kind != EffectKind::Levels &&
                        ef.kind != EffectKind::Sepia && ef.kind != EffectKind::Temperature &&
                        ef.kind != EffectKind::Posterize && ef.kind != EffectKind::Threshold) {
                        diag.add("%s: only tint/opacity/brightness effects apply to puppet layers; other effects ignored",
                                 label.c_str());
                        break;
                    }
                }
                const Json *als = obj.get("animationlayers");
                if (als && als->type == Json::Arr) {
                    for (size_t ai = 0; ai < als->a.size() && ai < 32; ai++) {
                        const Json &aj = als->a[ai];
                        if (aj.type != Json::Obj) {
                            diag.add("%s: animationlayers[%zu] is not an object; ignored", label.c_str(), ai);
                            continue;
                        }
                        PuppetAnimLayer pl;
                        double n = 0.0;
                        std::string smname;
                        if (aj.get("statemachine")) fb_json_str(aj.get("statemachine"), smname);
                        if (!smname.empty()) {
                            pl.statemachine = smname;
                            if (L.puppet && L.puppet->state_machines.find(smname) == L.puppet->state_machines.end()) {
                                diag.add("%s: animationlayers[%zu] references missing state machine '%s'; ignored",
                                         label.c_str(), ai, smname.c_str());
                                continue;
                            }
                        } else if (!aj.get("animation") || !fb_json_num(aj.get("animation"), n) || n < 0.0 ||
                                   n > 4294967295.0) {
                            diag.add("%s: animationlayers[%zu] has no valid animation id; ignored", label.c_str(), ai);
                            continue;
                        } else {
                            pl.animation = (uint32_t)std::llround(n);
                        }
                        if (aj.get("name")) fb_json_str(aj.get("name"), pl.name);
                        if (aj.get("visible")) {
                            bool b = true;
                            if (fb_json_bool(aj.get("visible"), b)) {
                                pl.visible = b;
                            } else {
                                diag.add("%s: animationlayers[%zu] visible binding unsupported; treated as visible",
                                         label.c_str(), ai);
                            }
                        }
                        if (aj.get("additive")) {
                            bool b = false;
                            if (fb_json_bool(aj.get("additive"), b)) pl.additive = b;
                        }
                        if (aj.get("blendin")) {
                            bool b = false;
                            if (fb_json_bool(aj.get("blendin"), b)) pl.blendin = b;
                        }
                        if (aj.get("blendout")) {
                            bool b = false;
                            if (fb_json_bool(aj.get("blendout"), b)) pl.blendout = b;
                        }
                        if (aj.get("blendtime")) {
                            double bt = 0.5;
                            if (fb_json_num(aj.get("blendtime"), bt) && std::isfinite(bt))
                                pl.blendtime = std::clamp(bt, 0.0, 10.0);
                        }
                        auto parse_anim_field = [&](const char *key, double &outv, bool &has_anim, Timeline &tl) {
                            const Json *f = aj.get(key);
                            if (!f) return;
                            (void)fb_json_num(f, outv);
                            if (const Json *an = fb_prop_animation(f)) {
                                if (fb_parse_timeline(an, label, key, tl, diag)) has_anim = true;
                            }
                        };
                        parse_anim_field("rate", pl.rate, pl.rate_anim, pl.tl_rate);
                        parse_anim_field("blend", pl.blend, pl.blend_anim, pl.tl_blend);
                        if (!std::isfinite(pl.rate)) pl.rate = 1.0;
                        if (!std::isfinite(pl.blend)) pl.blend = 1.0;
                        if (L.puppet && pl.statemachine.empty()) {
                            bool found = false;
                            for (const MdlClip &c : L.puppet->clips)
                                if (c.id == pl.animation) {
                                    found = true;
                                    break;
                                }
                            if (!found) {
                                diag.add("%s: animationlayers[%zu] references missing clip %u; ignored",
                                         label.c_str(), ai, pl.animation);
                                continue;
                            }
                        }
                        L.puppet_layers.push_back(std::move(pl));
                    }
                    if (als->a.size() > 32)
                        diag.add("%s: more than 32 animationlayers; extras ignored", label.c_str());
                }
            }
            layers.push_back(std::move(L));
        }
    }
    if (unsupported_fx_n > 0) {
        std::string names;
        for (size_t i = 0; i < unsupported_fx.size() && i < 4; i++) {
            if (i) names += ", ";
            names += unsupported_fx[i];
        }
        if (unsupported_fx.size() > 4) names += ", ...";
        diag.add("%d unsupported effect(s) skipped (first: %s)", unsupported_fx_n, names.c_str());
    }

    /* id -> layer index (first wins) */
    std::map<long long, int> ids;
    for (int i = 0; i < (int)layers.size(); i++) {
        if (!layers[i].has_id) continue;
        if (ids.find(layers[i].id) != ids.end()) {
            diag.add("%s: duplicate object id %lld; first id wins", layers[i].label.c_str(), layers[i].id);
            layers[i].has_id = false;
            continue;
        }
        ids[layers[i].id] = i;
    }
    /* resolve world transforms (parent chain with cycle/missing guards) */
    std::vector<int> order;
    order.reserve(layers.size());
    for (int i = 0; i < (int)layers.size(); i++) {
        if (layers[i].state != 0) continue;
        std::vector<int> chain;
        int parent_root = -1;
        int cur = i;
        while (cur >= 0 && layers[cur].state == 0) {
            if (chain.size() > 512) {
                diag.add("%s: parent chain too deep; local transform used", layers[cur].label.c_str());
                layers[cur].parent_idx = -1;
                parent_root = -1;
                break;
            }
            layers[cur].state = 1;
            chain.push_back(cur);
            if (!layers[cur].has_parent) {
                layers[cur].parent_idx = -1;
                parent_root = -1;
                break;
            }
            auto it = ids.find(layers[cur].parent_id);
            if (it == ids.end()) {
                diag.add("%s: parent id %lld not found; local transform used", layers[cur].label.c_str(),
                         layers[cur].parent_id);
                layers[cur].parent_idx = -1;
                parent_root = -1;
                break;
            }
            int p = it->second;
            if (layers[p].state == 1) {
                diag.add("%s: parent cycle detected; local transform used", layers[cur].label.c_str());
                layers[cur].parent_idx = -1;
                parent_root = -1;
                break;
            }
            layers[cur].parent_idx = p;
            if (layers[p].state == 2) {
                parent_root = p;
                break;
            }
            cur = p;
        }
        Mat2 base;
        if (parent_root >= 0) base = layers[parent_root].world;
        for (auto rit = chain.rbegin(); rit != chain.rend(); ++rit) {
            Layer &L = layers[*rit];
            L.world = fb_mat_mul(base, L.local);
            L.state = 2;
            base = L.world;
            order.push_back(*rit);
        }
    }

    /* M3.2o: resolve scene "attachment" names against the parent puppet's MDAT bones, then
     * rebuild world transforms parent-before-child including the rest-pose attachment. */
    for (Layer &L : layers) {
        if (L.attach_name.empty()) continue;
        if (L.parent_idx < 0 || (size_t)L.parent_idx >= layers.size() ||
            layers[(size_t)L.parent_idx].kind != LayerKind::Puppet || !layers[(size_t)L.parent_idx].puppet) {
            diag.add("%s: attachment '%s' needs a parent puppet layer; ignored", L.label.c_str(),
                     L.attach_name.c_str());
            L.attach_name.clear();
            continue;
        }
        const PuppetMesh &pm = *layers[(size_t)L.parent_idx].puppet;
        const MdlAttachment *found = nullptr;
        for (const MdlAttachment &a : pm.attachments)
            if (a.name == L.attach_name) {
                found = &a;
                break;
            }
        if (!found || found->bone < 0 || (size_t)found->bone >= pm.bones.size()) {
            diag.add("%s: attachment '%s' not found in parent puppet; ignored", L.label.c_str(),
                     L.attach_name.c_str());
            L.attach_name.clear();
            continue;
        }
        L.attach_bone = found->bone;
        L.attach_local = found->local;
    }
    for (int idx : order) {
        if (idx < 0 || (size_t)idx >= layers.size()) continue;
        Layer &L = layers[(size_t)idx];
        if (L.parent_idx < 0 || (size_t)L.parent_idx >= layers.size()) continue;
        const Layer &par = layers[(size_t)L.parent_idx];
        if (L.attach_bone >= 0 && par.kind == LayerKind::Puppet && par.puppet &&
            (size_t)L.attach_bone < par.puppet->bones.size()) {
            const Mat4 att = fb_m4_mul(par.puppet->bones[(size_t)L.attach_bone].rest_world, L.attach_local);
            L.world = fb_mat_mul(fb_mat_mul(par.world, fb_puppet_mat2(att)), L.local);
        } else {
            L.world = fb_mat_mul(par.world, L.local);
        }
    }

    /* Pre-validate composed world transforms once so recomposition stays cheap. */
    for (Layer &L : layers) {
        if (!fb_mat_finite(L.world)) {
            diag.add("%s: non-finite transform; layer skipped", L.label.c_str());
            L.skip = true;
            continue;
        }
        const double det = L.world.a * L.world.d - L.world.b * L.world.c;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) {
            diag.add("%s: degenerate transform; layer skipped", L.label.c_str());
            L.skip = true;
        }
    }
    sc.layers = std::move(layers);
    sc.order = std::move(order);
    sc.anim_runtime.assign(sc.layers.size(), {});
    for (size_t i = 0; i < sc.layers.size(); i++)
        if (sc.layers[i].kind == LayerKind::Puppet)
            sc.anim_runtime[i].resize(sc.layers[i].puppet_layers.size());
    sc.layer_tweens.assign(sc.layers.size(), {});
    sc.next_tween_id = 1;
    sc.anim_rt_time = -1.0;
    sc.anim_time = 0.0;
    sc.animated = false;
    sc.dynamic = false;
    sc.shared_vars = std::make_shared<std::map<std::string, ScriptValue>>();
    sc.ls_screen.clear();
    sc.ls_global.clear();
    sc.ls_loaded = false;
    sc.has_blur = false;
    sc.has_cursor_events = false;
    sc.prev_left_down = false;
    sc.cursor_press_layer = -1;
    sc.cursor_hover_layer = -1;
    sc.cursor_prev_wx = sc.cursor_prev_wy = 0.0;
    sc.cursor_have_prev = false;
    sc.ev_wx = sc.ev_wy = sc.ev_lx = sc.ev_ly = 0.0;
    sc.blur_a.clear();
    sc.blur_b.clear();
    /* M3.3k: scene-global scripts (top-level "scripts"): entries may be { "script": source },
     * { "file": "scripts/x.js" } or a plain string (a ".js" path or inline source). They run
     * each build before any layer scripting and share `shared` with layer scripts. */
    sc.scene_scripts.clear();
    if (const Json *ss = root.get("scripts"); ss && ss->type == Json::Arr) {
        int ssi = 0;
        for (const Json &e : ss->a) {
            std::string src, sfile;
            if (e.type == Json::Str) {
                const bool looks_path = e.s.find('\n') == std::string::npos && e.s.size() > 3 &&
                                        e.s.compare(e.s.size() - 3, 3, ".js") == 0;
                if (looks_path) sfile = e.s;
                else src = e.s;
            } else if (e.type == Json::Obj) {
                std::string s2;
                if (e.get("script") && fb_json_str(e.get("script"), s2)) src = s2;
                if (src.empty() && e.get("file") && fb_json_str(e.get("file"), sfile)) {
                    std::vector<uint8_t> fb_bytes;
                    std::string frerr;
                    if (fb_vfs_read(vfs, sfile, fb_bytes, frerr))
                        src.assign(fb_bytes.begin(), fb_bytes.end());
                    else {
                        diag.add("scene script '%s' not found", sfile.c_str());
                        continue;
                    }
                }
            }
            if (src.empty()) continue;
            std::string slabel = "scene.scripts[" + std::to_string(ssi++) + "]";
            PropScript ps;
            if (fb_compile_script_src(src, slabel, "scene", ps, diag, &vfs, false))
                sc.scene_scripts.push_back(std::move(ps));
        }
    }
    if (!sc.scene_scripts.empty()) sc.animated = true;
    for (const Layer &L : sc.layers) {
        if (L.skip) continue;
        auto playing = [](const Timeline &tl) { return tl.any() && !tl.paused; };
        bool has_tl = L.anim_origin.any() || L.anim_scale.any() || L.anim_angles.any() || L.anim_color.any() ||
                      L.anim_alpha.any() || L.anim_brightness.any();
        bool has_playing = playing(L.anim_origin) || playing(L.anim_scale) || playing(L.anim_angles) ||
                           playing(L.anim_color) || playing(L.anim_alpha) || playing(L.anim_brightness);
        if (L.sprite || has_tl) sc.animated = true;
        if (L.kind == LayerKind::Puppet && L.puppet && !L.puppet_layers.empty() && L.puppet->has_animation_section) {
            sc.animated = true;
            sc.dynamic = true;
        }
        bool has_script = L.sc_origin.has() || L.sc_scale.has() || L.sc_angles.has() || L.sc_color.has() ||
                          L.sc_alpha.has() || L.sc_brightness.has() || L.sc_visible.has();
        if (has_script) {
            sc.animated = true;
            sc.dynamic = true;
        }
        if (fb_layer_has_cursor(L)) sc.has_cursor_events = true;
        if (L.kind == LayerKind::Particle && L.particle && L.particle->has_override_script()) sc.dynamic = true;
        bool has_scroll = false, has_blur = false, fx_playing = false;
        for (const LayerEffect &ef : L.effects) {
            if (ef.kind == EffectKind::Scroll && (std::fabs(ef.scroll_x) > 1e-9 || std::fabs(ef.scroll_y) > 1e-9))
                has_scroll = true;
            if (ef.kind == EffectKind::Blur && (ef.blur_x > 1e-9 || ef.blur_y > 1e-9)) has_blur = true;
            if (ef.kind == EffectKind::DirectionalBlur && ef.dir_length > 1e-9) has_blur = true;
            if (ef.kind == EffectKind::Glow && (ef.glow_x > 1e-9 || ef.glow_y > 1e-9 || ef.glow_intensity > 1e-9))
                has_blur = true;
            if (ef.kind == EffectKind::Bloom && (ef.glow_x > 1e-9 || ef.glow_y > 1e-9 || ef.glow_intensity > 1e-9))
                has_blur = true;
            if (ef.kind == EffectKind::Pixelate && (ef.pixel_x > 1e-9 || ef.pixel_y > 1e-9)) has_blur = true;
            if (ef.kind == EffectKind::ChromaticAberration && ef.chroma_strength > 1e-9) has_blur = true;
            if (ef.kind == EffectKind::CustomShader && !ef.shader_passes.empty() && ef.shader_passes[0] &&
                ef.shader_passes[0]->valid)
                has_blur = true;
            auto animating = [](const Timeline &tl) { return tl.any() && !tl.paused; };
            if (animating(ef.anim_color) || animating(ef.anim_alpha) || animating(ef.anim_brightness) ||
                animating(ef.anim_speed) || animating(ef.anim_repeat) || animating(ef.anim_blur) ||
                animating(ef.anim_hue) || animating(ef.anim_saturation) || animating(ef.anim_contrast) ||
                animating(ef.anim_colorize) || animating(ef.anim_amount) || animating(ef.anim_invert) ||
                animating(ef.anim_vibrance))
                fx_playing = true;
            if (ef.sc_color.has() || ef.sc_alpha.has() || ef.sc_brightness.has() || ef.sc_speed.has() ||
                ef.sc_repeat.has() || ef.sc_blur.has() || ef.sc_hue.has() || ef.sc_saturation.has() ||
                ef.sc_contrast.has() || ef.sc_colorize.has() || ef.sc_amount.has() || ef.sc_invert.has() ||
                ef.sc_vibrance.has())
                fx_playing = true;
            if (ef.kind == EffectKind::CustomShader) {
                for (const auto &fx : ef.shader_passes) {
                    if (!fx) continue;
                    for (const ShaderUniform &u : fx->uniforms) {
                        if (animating(u.anim)) fx_playing = true;
                        if (u.script.has()) fx_playing = true;
                    }
                }
            }
        }
        if (L.sprite || has_playing || has_scroll || fx_playing) sc.dynamic = true;
        if (L.kind == LayerKind::Image && L.tex && L.tex->is_video) {
            sc.animated = true;
            sc.dynamic = true;
        }
        if (has_blur) sc.has_blur = true;
    }
    sc.eval_layers.clear();
    return 0;
}

static double fb_mono_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

/* M3.1b: samples timelines into per-frame layer states and rebuilds local/world transforms
 * parent-before-child. No-op for scenes without animations (cached layers stay as opened). */
/* M3.3k: runs scene-global scripts for the current time (before any layer evaluation). */
static void fb_run_scene_scripts(FbScene &sc, double t) {
    if (sc.scene_scripts.empty()) return;
    std::map<std::string, ScriptValue> sp;
    fb_script_scene_props(sc, t, sp);
    ScriptCtx ctx;
    ctx.user = &sc.user_props;
    ctx.scene = &sp;
    ctx.audio = &fb_audio_view(sc);
    ctx.input_sx = sc.input_screen_x;
    ctx.input_sy = sc.input_screen_y;
    ctx.input_wx = sc.input_world_x;
    ctx.input_wy = sc.input_world_y;
    ctx.input_left = sc.input_left_down;
    ctx.view_w = sc.view_w;
    ctx.view_h = sc.view_h;
    ctx.ev_wx = sc.ev_wx;
    ctx.ev_wy = sc.ev_wy;
    ctx.ev_lx = sc.ev_lx;
    ctx.ev_ly = sc.ev_ly;
    ctx.fb = &sc;
    ctx.layer_index = -1;
    for (PropScript &ss : sc.scene_scripts) {
        if (!ss.prog || !ss.rt) continue;
        ScriptValue r;
        if (ss.prog->body.empty()) {
            (void)fb_script_pump(ss, t, &ctx);
        } else {
            (void)fb_script_eval(ss, ScriptValue::number(t), t, r, &ctx);
        }
    }
}

static void fb_build_eval(FbScene &sc) {
    fb_run_scene_scripts(sc, sc.anim_time);
    if (!sc.animated) return;
    /* M3.2p: scrubbing backwards resets script-driven animation layer runtime state. */
    if (sc.anim_rt_time < 0.0 || sc.anim_time + 1e-9 < sc.anim_rt_time) {
        for (auto &v : sc.anim_runtime)
            for (PuppetAnimRuntime &r : v) r = PuppetAnimRuntime();
        for (auto &v : sc.layer_tweens)
            for (LayerTween &tw : v)
                if (!tw.stopped) tw.complete_fired = false;
    }
    sc.anim_rt_time = sc.anim_time;
    const size_t n = sc.layers.size();
    sc.eval_layers.resize(n);
    for (int idx : sc.order) {
        if (idx < 0 || (size_t)idx >= n) continue;
        const Layer &base = sc.layers[(size_t)idx];
        Layer &out = sc.eval_layers[(size_t)idx];
        out = base;
        const double t = sc.anim_time;
        double v[3];
        if (base.anim_origin.any()) {
            double b[2] = {base.lx, base.ly};
            if (fb_tl_eval(base.anim_origin, b, v, 2, t)) {
                out.lx = v[0];
                out.ly = v[1];
            }
        }
        if (base.anim_scale.any()) {
            double b[2] = {base.sx, base.sy};
            if (fb_tl_eval(base.anim_scale, b, v, 2, t)) {
                out.sx = v[0];
                out.sy = v[1];
            }
        }
        if (base.anim_angles.any()) {
            double b[1] = {base.angle};
            if (fb_tl_eval(base.anim_angles, b, v, 1, t)) out.angle = v[0];
        }
        if (base.anim_color.any()) {
            double b[3] = {base.cr, base.cg, base.cb};
            if (fb_tl_eval(base.anim_color, b, v, 3, t)) {
                out.cr = v[0];
                out.cg = v[1];
                out.cb = v[2];
            }
        }
        if (base.anim_alpha.any()) {
            double b[1] = {base.alpha};
            if (fb_tl_eval(base.anim_alpha, b, v, 1, t)) out.alpha = v[0];
        }
        if (base.anim_brightness.any()) {
            double b[1] = {base.brightness};
            if (fb_tl_eval(base.anim_brightness, b, v, 1, t)) out.brightness = v[0];
        }
        std::vector<PuppetAnimRuntime> *anims =
            (base.kind == LayerKind::Puppet && (size_t)idx < sc.anim_runtime.size() && !sc.anim_runtime[(size_t)idx].empty())
                ? &sc.anim_runtime[(size_t)idx]
                : nullptr;
        fb_eval_scripts(sc, base, out, t, anims, idx);
        if (out.kind == LayerKind::Puppet && out.puppet)
            out.pose = fb_puppet_eval_pose(*out.puppet, base.puppet_layers, anims, t);
        if (!std::isfinite(out.lx) || !std::isfinite(out.ly) || !std::isfinite(out.sx) ||
            !std::isfinite(out.sy) || !std::isfinite(out.angle) || !std::isfinite(out.alpha) ||
            !std::isfinite(out.cr) || !std::isfinite(out.cg) || !std::isfinite(out.cb) ||
            !std::isfinite(out.brightness)) {
            out.skip = true;
            continue;
        }
        double cs = std::cos(out.angle), sn = std::sin(out.angle);
        out.local.a = cs * out.sx;
        out.local.b = -sn * out.sy;
        out.local.c = sn * out.sx;
        out.local.d = cs * out.sy;
        out.local.tx = out.lx;
        out.local.ty = out.ly;
        if (!fb_mat_finite(out.local)) {
            out.skip = true;
            continue;
        }
        if (!out.skip && out.parent_idx >= 0 && (size_t)out.parent_idx < n && out.parent_idx != idx) {
            const Layer &par = sc.eval_layers[(size_t)out.parent_idx];
            if (par.skip) {
                out.skip = true;
                continue;
            }
            if (out.attach_bone >= 0 && par.kind == LayerKind::Puppet && par.puppet &&
                (size_t)out.attach_bone < par.puppet->bones.size()) {
                const Mat4 post = (par.pose && (size_t)out.attach_bone < par.pose->bone_world.size())
                                      ? par.pose->bone_world[(size_t)out.attach_bone]
                                      : par.puppet->bones[(size_t)out.attach_bone].rest_world;
                const Mat2 att = fb_puppet_mat2(fb_m4_mul(post, out.attach_local));
                out.world = fb_mat_mul(fb_mat_mul(par.world, att), out.local);
            } else {
                out.world = fb_mat_mul(par.world, out.local);
            }
        } else {
            out.world = out.local;
        }
        if (!fb_mat_finite(out.world)) {
            out.skip = true;
            continue;
        }
        double det = out.world.a * out.world.d - out.world.b * out.world.c;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) out.skip = true;
    }
}

static void fb_parallax_offset(const FbScene &sc, const Layer &L, double cx, double cy,
                               double &ox, double &oy) {
    const double cam_scale = std::clamp(sc.cam_amount * sc.cam_mouse, 0.0, kMaxCameraParallaxScale);
    const double amp = kParallaxAmplitudeUnits * cam_scale;
    ox = std::clamp(L.parallax_x * amp * cx, -kMaxParallaxOffsetUnits, kMaxParallaxOffsetUnits);
    oy = -std::clamp(L.parallax_y * amp * cy, -kMaxParallaxOffsetUnits, kMaxParallaxOffsetUnits);
}

/* ---- M3.2t color transforms (hue rotation, saturation, contrast, colorize) ---- */
static inline double fb_luma601(double r, double g, double b) { return 0.299 * r + 0.587 * g + 0.114 * b; }
/* Applies effect affine E after the current transform (xf <- E * xf). */
static void fb_xf_push(ColorXf &xf, const double E[3][4]) {
    ColorXf out;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++)
            out.m[i][j] = E[i][0] * xf.m[0][j] + E[i][1] * xf.m[1][j] + E[i][2] * xf.m[2][j];
        out.m[i][3] = E[i][0] * xf.m[0][3] + E[i][1] * xf.m[1][3] + E[i][2] * xf.m[2][3] + E[i][3];
    }
    xf = out;
    xf.identity = false;
}
static inline void fb_xf_apply_d(double &r, double &g, double &b, const ColorXf &xf, const ColorPost &post) {
    double rr = r, gg = g, bb = b;
    if (!xf.identity) {
        const double in[3] = {rr, gg, bb};
        rr = xf.m[0][0] * in[0] + xf.m[0][1] * in[1] + xf.m[0][2] * in[2] + xf.m[0][3];
        gg = xf.m[1][0] * in[0] + xf.m[1][1] * in[1] + xf.m[1][2] * in[2] + xf.m[1][3];
        bb = xf.m[2][0] * in[0] + xf.m[2][1] * in[1] + xf.m[2][2] * in[2] + xf.m[2][3];
    }
    if (post.vibrance != 0.0) {
        /* M3.2u vibrance: boost chroma proportional to (1 - current saturation); negative desaturates. */
        const double l = fb_luma601(rr, gg, bb);
        const double mx = std::max(rr, std::max(gg, bb)), mn = std::min(rr, std::min(gg, bb));
        const double k = post.vibrance >= 0.0 ? 1.0 + post.vibrance * (1.0 - (mx - mn)) : 1.0 + post.vibrance;
        rr = l + (rr - l) * k;
        gg = l + (gg - l) * k;
        bb = l + (bb - l) * k;
    }
    rr = std::clamp(rr, 0.0, 1.0);
    gg = std::clamp(gg, 0.0, 1.0);
    bb = std::clamp(bb, 0.0, 1.0);
    if (post.posterize >= 2.0) {
        /* M3.2v posterize: round to (levels - 1) steps. */
        const double n = post.posterize - 1.0;
        rr = std::clamp(std::floor(rr * n + 0.5) / n, 0.0, 1.0);
        gg = std::clamp(std::floor(gg * n + 0.5) / n, 0.0, 1.0);
        bb = std::clamp(std::floor(bb * n + 0.5) / n, 0.0, 1.0);
    }
    if (post.threshold_on) {
        /* M3.2v threshold: hard cut on luma. */
        const double l = fb_luma601(rr, gg, bb);
        const double v = l >= post.threshold ? 1.0 : 0.0;
        rr = gg = bb = v;
    } else if (post.bright_pass) {
        /* M3.2y bloom bright-pass: keep original color above the luma threshold, zero below. */
        const double l = fb_luma601(rr, gg, bb);
        if (l < post.threshold) rr = gg = bb = 0.0;
    }
    r = rr;
    g = gg;
    b = bb;
}
/* Applies the layer color transform + post stages to a premultiplied texel (unpremultiply,
 * transform, clamp, premultiply). */
static inline void fb_xf_premul(const ColorXf &xf, const ColorPost &post, double &r, double &g, double &b,
                                double a) {
    if ((xf.identity && post.vibrance == 0.0 && post.posterize < 2.0 && !post.threshold_on && !post.bright_pass) ||
        !(a > 1e-9))
        return;
    double sr = r / a, sg = g / a, sb = b / a;
    fb_xf_apply_d(sr, sg, sb, xf, post);
    r = sr * a;
    g = sg * a;
    b = sb * a;
}

/* Effective per-layer look: timeline state is already in L; effects fold into color/alpha
 * multipliers, a 3x4 color transform, a UV scroll affine and blur radii. */
struct ShaderPassLook {
    std::shared_ptr<ShaderFx> fx;
    std::vector<ShaderUniform> uniforms;    /* M3.4b evaluated per-pass uniform values */
    std::vector<ShaderUniform> vs_uniforms; /* M3.4l vertex-stage uniform values (static constants) */
};
struct LayerLook {
    double tint_r = 1.0, tint_g = 1.0, tint_b = 1.0;
    double alpha_mul = 1.0;
    ColorXf xf; /* M3.2t color effects (applied to straight texel RGB before tint/brightness) */
    ColorPost post; /* M3.2u/v vibrance/posterize/threshold applied after xf */
    bool has_scroll = false;
    double u_scale = 1.0, u_add = 0.0, v_scale = 1.0, v_add = 0.0;
    bool has_blur = false;
    double blur_x = 0.0, blur_y = 0.0;
    /* M3.2w directional blur: unit direction in pixel space and sample radius each side. */
    bool blur_dir = false;
    double blur_dx = 0.0, blur_dy = 0.0;
    int blur_radius = 0;
    /* M3.2x glow / M3.2y bloom: blurred copy added over the canvas before the sharp layer */
    bool glow = false;
    bool glow_bright_pass = false; /* M3.2y bloom: bright-pass the layer before blurring */
    double glow_threshold = 0.5;
    double glow_intensity = 1.0;
    /* M3.2z pixelate: snap each output pixel to its block-centre source pixel */
    bool pixelate = false;
    int pixel_bx = 1, pixel_by = 1;
    /* M3.3a chromatic aberration: radial RGB channel split */
    bool chroma = false;
    double chroma_strength = 0.0;
    /* M3.4a/c custom shader pass chain */
    bool shader = false;
    std::vector<ShaderPassLook> shader_passes;
};

static void fb_layer_look(const FbScene &sc, const Layer &L, double t, LayerLook &lk) {
    std::map<std::string, ScriptValue> lp, sp;
    ScriptCtx ctx = fb_make_script_ctx(sc, L, t, lp, sp);
    for (const LayerEffect &ef : L.effects) {
        switch (ef.kind) {
        case EffectKind::Tint: {
            double c[3] = {ef.r, ef.g, ef.b};
            if (ef.anim_color.any()) {
                double o[3];
                if (fb_tl_eval(ef.anim_color, c, o, 3, t))
                    for (int k = 0; k < 3; k++)
                        if (std::isfinite(o[k])) c[k] = o[k];
            }
            if (ef.sc_color.has()) {
                ScriptValue r;
                double sv[3];
                ScriptValue arg = ScriptValue::array(
                    {ScriptValue::number(ef.r), ScriptValue::number(ef.g), ScriptValue::number(ef.b)});
                if (fb_script_eval(ef.sc_color, arg, t, r, &ctx) && fb_script_to_vec(r, sv, 3)) {
                    c[0] = sv[0];
                    c[1] = sv[1];
                    c[2] = sv[2];
                }
            }
            lk.tint_r *= std::clamp(c[0], 0.0, 4.0);
            lk.tint_g *= std::clamp(c[1], 0.0, 4.0);
            lk.tint_b *= std::clamp(c[2], 0.0, 4.0);
            break;
        }
        case EffectKind::Opacity: {
            double a = ef.alpha;
            if (ef.anim_alpha.any()) {
                double b[1] = {ef.alpha}, o[1] = {ef.alpha};
                if (fb_tl_eval(ef.anim_alpha, b, o, 1, t) && std::isfinite(o[0])) a = o[0];
            }
            if (ef.sc_alpha.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_alpha, ScriptValue::number(ef.alpha), t, r, &ctx) && fb_script_to_num(r, sv)) a = sv;
            }
            lk.alpha_mul *= std::clamp(a, 0.0, 4.0);
            break;
        }
        case EffectKind::Brightness: {
            double v = ef.brightness;
            if (ef.anim_brightness.any()) {
                double b[1] = {ef.brightness}, o[1] = {ef.brightness};
                if (fb_tl_eval(ef.anim_brightness, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_brightness.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_brightness, ScriptValue::number(ef.brightness), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    v = sv;
            }
            v = std::clamp(v, 0.0, 8.0);
            lk.tint_r *= v;
            lk.tint_g *= v;
            lk.tint_b *= v;
            break;
        }
        case EffectKind::Scroll: {
            double sx = ef.scroll_x, sy = ef.scroll_y, rx = ef.repeat_x, ry = ef.repeat_y;
            if (ef.anim_speed.any()) {
                double b[2] = {ef.scroll_x, ef.scroll_y}, o[2];
                if (fb_tl_eval(ef.anim_speed, b, o, 2, t)) {
                    if (std::isfinite(o[0])) sx = o[0];
                    if (std::isfinite(o[1])) sy = o[1];
                }
            }
            if (ef.anim_repeat.any()) {
                double b[2] = {ef.repeat_x, ef.repeat_y}, o[2];
                if (fb_tl_eval(ef.anim_repeat, b, o, 2, t)) {
                    if (std::isfinite(o[0])) rx = o[0];
                    if (std::isfinite(o[1])) ry = o[1];
                }
            }
            if (ef.sc_speed.has()) {
                ScriptValue r;
                double sv[2];
                ScriptValue arg =
                    ScriptValue::array({ScriptValue::number(ef.scroll_x), ScriptValue::number(ef.scroll_y)});
                if (fb_script_eval(ef.sc_speed, arg, t, r, &ctx) && fb_script_to_vec(r, sv, 2)) {
                    sx = sv[0];
                    sy = sv[1];
                }
            }
            if (ef.sc_repeat.has()) {
                ScriptValue r;
                double sv[2];
                ScriptValue arg =
                    ScriptValue::array({ScriptValue::number(ef.repeat_x), ScriptValue::number(ef.repeat_y)});
                if (fb_script_eval(ef.sc_repeat, arg, t, r, &ctx) && fb_script_to_vec(r, sv, 2)) {
                    rx = sv[0];
                    ry = sv[1];
                }
            }
            sx = std::clamp(sx, -100.0, 100.0);
            sy = std::clamp(sy, -100.0, 100.0);
            if (!std::isfinite(rx) || std::fabs(rx) < 1e-3) rx = rx < 0.0 ? -0.01 : 0.01;
            if (!std::isfinite(ry) || std::fabs(ry) < 1e-3) ry = ry < 0.0 ? -0.01 : 0.01;
            rx = std::clamp(rx, -100.0, 100.0);
            ry = std::clamp(ry, -100.0, 100.0);
            double ns = lk.u_scale * rx;
            double na = lk.u_add * rx + sx * t;
            lk.u_scale = ns;
            lk.u_add = na;
            ns = lk.v_scale * ry;
            na = lk.v_add * ry + sy * t;
            lk.v_scale = ns;
            lk.v_add = na;
            lk.has_scroll = true;
            break;
        }
        case EffectKind::Blur: {
            double bx = ef.blur_x, by = ef.blur_y;
            if (ef.anim_blur.any()) {
                double b[2] = {ef.blur_x, ef.blur_y}, o[2];
                if (fb_tl_eval(ef.anim_blur, b, o, 2, t)) {
                    if (std::isfinite(o[0])) bx = o[0];
                    if (std::isfinite(o[1])) by = o[1];
                }
            }
            if (ef.sc_blur.has()) {
                ScriptValue r;
                double sv[2];
                ScriptValue arg =
                    ScriptValue::array({ScriptValue::number(ef.blur_x), ScriptValue::number(ef.blur_y)});
                if (fb_script_eval(ef.sc_blur, arg, t, r, &ctx) && fb_script_to_vec(r, sv, 2)) {
                    bx = sv[0];
                    by = sv[1];
                }
            }
            lk.blur_dir = false;
            lk.blur_radius = 0;
            lk.glow = false;
            lk.has_blur = true;
            lk.blur_x = std::clamp(std::fabs(bx), 0.0, 32.0);
            lk.blur_y = std::clamp(std::fabs(by), 0.0, 32.0);
            break;
        }
        case EffectKind::Hue: {
            double v = ef.hue;
            if (ef.anim_hue.any()) {
                double b[1] = {ef.hue}, o[1] = {ef.hue};
                if (fb_tl_eval(ef.anim_hue, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_hue.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_hue, ScriptValue::number(ef.hue), t, r, &ctx) && fb_script_to_num(r, sv))
                    v = sv;
            }
            const double th = (std::isfinite(v) ? v : 0.0) * 3.14159265358979323846 / 180.0;
            const double c = std::cos(th), s = std::sin(th), k = 1.0 - c, q = 1.0 / 3.0, h = s * 0.57735026918962576;
            const double E[3][4] = {{c + k * q, k * q - h, k * q + h, 0.0},
                                    {k * q + h, c + k * q, k * q - h, 0.0},
                                    {k * q - h, k * q + h, c + k * q, 0.0}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Saturation: {
            double v = ef.saturation;
            if (ef.anim_saturation.any()) {
                double b[1] = {ef.saturation}, o[1] = {ef.saturation};
                if (fb_tl_eval(ef.anim_saturation, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_saturation.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_saturation, ScriptValue::number(ef.saturation), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    v = sv;
            }
            const double s = std::clamp(std::isfinite(v) ? v : 1.0, 0.0, 4.0), k = 1.0 - s;
            const double lr = 0.299, lg = 0.587, lb = 0.114;
            const double E[3][4] = {{s + k * lr, k * lg, k * lb, 0.0},
                                    {k * lr, s + k * lg, k * lb, 0.0},
                                    {k * lr, k * lg, s + k * lb, 0.0}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Contrast: {
            double v = ef.contrast;
            if (ef.anim_contrast.any()) {
                double b[1] = {ef.contrast}, o[1] = {ef.contrast};
                if (fb_tl_eval(ef.anim_contrast, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_contrast.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_contrast, ScriptValue::number(ef.contrast), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    v = sv;
            }
            const double s = std::clamp(std::isfinite(v) ? v : 1.0, 0.0, 4.0), off = 0.5 * (1.0 - s);
            const double E[3][4] = {{s, 0.0, 0.0, off}, {0.0, s, 0.0, off}, {0.0, 0.0, s, off}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Colorize: {
            double col[3] = {ef.colorize_r, ef.colorize_g, ef.colorize_b};
            double amt = ef.colorize_amount;
            if (ef.anim_colorize.any()) {
                double o[3];
                if (fb_tl_eval(ef.anim_colorize, col, o, 3, t))
                    for (int k = 0; k < 3; k++)
                        if (std::isfinite(o[k])) col[k] = o[k];
            }
            if (ef.sc_colorize.has()) {
                ScriptValue r;
                double sv[3];
                ScriptValue arg = ScriptValue::array(
                    {ScriptValue::number(ef.colorize_r), ScriptValue::number(ef.colorize_g),
                     ScriptValue::number(ef.colorize_b)});
                if (fb_script_eval(ef.sc_colorize, arg, t, r, &ctx) && fb_script_to_vec(r, sv, 3)) {
                    col[0] = sv[0];
                    col[1] = sv[1];
                    col[2] = sv[2];
                }
            }
            if (ef.anim_amount.any()) {
                double b[1] = {ef.colorize_amount}, o[1] = {ef.colorize_amount};
                if (fb_tl_eval(ef.anim_amount, b, o, 1, t) && std::isfinite(o[0])) amt = o[0];
            }
            if (ef.sc_amount.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_amount, ScriptValue::number(ef.colorize_amount), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    amt = sv;
            }
            const double a = std::clamp(std::isfinite(amt) ? amt : 1.0, 0.0, 4.0), k = 1.0 - a;
            const double lr = 0.299, lg = 0.587, lb = 0.114;
            const double cr = std::clamp(col[0], 0.0, 4.0), cg = std::clamp(col[1], 0.0, 4.0),
                         cb = std::clamp(col[2], 0.0, 4.0);
            const double E[3][4] = {{k + a * cr * lr, a * cr * lg, a * cr * lb, 0.0},
                                    {a * cg * lr, k + a * cg * lg, a * cg * lb, 0.0},
                                    {a * cb * lr, a * cb * lg, k + a * cb * lb, 0.0}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Invert: {
            double v = ef.invert_amount;
            if (ef.anim_invert.any()) {
                double b[1] = {ef.invert_amount}, o[1] = {ef.invert_amount};
                if (fb_tl_eval(ef.anim_invert, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_invert.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_invert, ScriptValue::number(ef.invert_amount), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    v = sv;
            }
            const double a = std::clamp(std::isfinite(v) ? v : 1.0, 0.0, 1.0);
            const double d = 1.0 - 2.0 * a;
            const double E[3][4] = {{d, 0.0, 0.0, a}, {0.0, d, 0.0, a}, {0.0, 0.0, d, a}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Vibrance: {
            double v = ef.vibrance;
            if (ef.anim_vibrance.any()) {
                double b[1] = {ef.vibrance}, o[1] = {ef.vibrance};
                if (fb_tl_eval(ef.anim_vibrance, b, o, 1, t) && std::isfinite(o[0])) v = o[0];
            }
            if (ef.sc_vibrance.has()) {
                ScriptValue r;
                double sv = 0.0;
                if (fb_script_eval(ef.sc_vibrance, ScriptValue::number(ef.vibrance), t, r, &ctx) &&
                    fb_script_to_num(r, sv))
                    v = sv;
            }
            lk.post.vibrance = std::clamp(lk.post.vibrance + (std::isfinite(v) ? v : 0.0), -1.0, 4.0);
            break;
        }
        case EffectKind::Levels: {
            const double wb = ef.levels_white - ef.levels_black;
            const double s = 1.0 / std::max(wb, 1e-3), off = -ef.levels_black * s;
            const double E[3][4] = {{s, 0.0, 0.0, off}, {0.0, s, 0.0, off}, {0.0, 0.0, s, off}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Sepia: {
            static const double kSepia[3][3] = {{0.393, 0.769, 0.189}, {0.349, 0.686, 0.168},
                                                {0.272, 0.534, 0.131}};
            const double a = std::clamp(ef.sepia_amount, 0.0, 1.0);
            double E[3][4];
            for (int i = 0; i < 3; i++) {
                for (int j = 0; j < 3; j++) E[i][j] = (i == j ? 1.0 - a : 0.0) + a * kSepia[i][j];
                E[i][3] = 0.0;
            }
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Temperature: {
            const double t = std::clamp(ef.temperature, -1.0, 1.0);
            const double ti = std::clamp(ef.tint_amount, -1.0, 1.0);
            const double rg = (1.0 + 0.5 * t) * (1.0 - 0.25 * ti);
            const double gg = 1.0 + 0.5 * ti;
            const double bg = (1.0 - 0.5 * t) * (1.0 - 0.25 * ti);
            const double E[3][4] = {{rg, 0.0, 0.0, 0.0}, {0.0, gg, 0.0, 0.0}, {0.0, 0.0, bg, 0.0}};
            fb_xf_push(lk.xf, E);
            break;
        }
        case EffectKind::Posterize: {
            const double n = std::clamp(ef.posterize_levels, 2.0, 16.0);
            lk.post.posterize = n;
            break;
        }
        case EffectKind::Threshold: {
            lk.post.threshold_on = true;
            lk.post.threshold = std::clamp(ef.threshold, 0.0, 1.0);
            break;
        }
        case EffectKind::DirectionalBlur: {
            const double rad = ef.dir_angle * 3.14159265358979323846 / 180.0;
            const int r = std::clamp(
                (int)std::llround(std::clamp(ef.dir_length, 0.0, 8.0) * kBlurPxPerScale * 0.5), 0,
                kMaxBlurRadiusPx);
            lk.blur_dir = true;
            lk.blur_dx = std::cos(rad);
            lk.blur_dy = std::sin(rad);
            lk.blur_radius = r;
            lk.glow = false;
            lk.has_blur = r > 0;
            break;
        }
        case EffectKind::Glow: {
            lk.blur_dir = false;
            lk.blur_radius = 0;
            lk.glow = true;
            lk.glow_bright_pass = false;
            lk.glow_intensity = std::clamp(ef.glow_intensity, 0.0, 8.0);
            lk.blur_x = std::clamp(ef.glow_x, 0.0, 32.0);
            lk.blur_y = std::clamp(ef.glow_y, 0.0, 32.0);
            lk.has_blur = true;
            break;
        }
        case EffectKind::Bloom: {
            lk.blur_dir = false;
            lk.blur_radius = 0;
            lk.glow = true;
            lk.glow_bright_pass = true;
            lk.glow_threshold = std::clamp(ef.glow_threshold, 0.0, 1.0);
            lk.glow_intensity = std::clamp(ef.glow_intensity, 0.0, 8.0);
            lk.blur_x = std::clamp(ef.glow_x, 0.0, 32.0);
            lk.blur_y = std::clamp(ef.glow_y, 0.0, 32.0);
            lk.has_blur = true;
            break;
        }
        case EffectKind::Pixelate: {
            const int bx = std::clamp((int)std::llround(std::clamp(ef.pixel_x, 0.0, 8.0) * kBlurPxPerScale), 1,
                                      kMaxBlurRadiusPx);
            const int by = std::clamp((int)std::llround(std::clamp(ef.pixel_y, 0.0, 8.0) * kBlurPxPerScale), 1,
                                      kMaxBlurRadiusPx);
            lk.pixelate = bx > 1 || by > 1;
            lk.pixel_bx = bx;
            lk.pixel_by = by;
            break;
        }
        case EffectKind::ChromaticAberration: {
            lk.chroma = ef.chroma_strength > 0.0;
            lk.chroma_strength = std::clamp(ef.chroma_strength, 0.0, 0.5);
            break;
        }
        case EffectKind::CustomShader: {
            for (const auto &fx : ef.shader_passes) {
                if (!fx || !fx->valid) continue;
                ShaderPassLook pl;
                pl.fx = fx;
                pl.uniforms = fx->uniforms;
                if (fx->vertex) pl.vs_uniforms = fx->vertex->uniforms;
                for (ShaderUniform &u : pl.uniforms) {
                    if (u.rows > 1) continue; /* M3.4i: matrix uniforms are static constants */
                    if (u.anim.any()) {
                        double base[4] = {u.val[0], u.val[1], u.val[2], u.val[3]};
                        double outv[4] = {base[0], base[1], base[2], base[3]};
                        if (fb_tl_eval(u.anim, base, outv, u.comps, t)) {
                            for (int k = 0; k < u.comps && k < 4; k++)
                                if (std::isfinite(outv[k])) u.val[k] = (float)outv[k];
                        }
                    }
                    if (u.script.has()) {
                        ScriptValue arg = ScriptValue::array({ScriptValue::number(u.val[0]),
                                                              ScriptValue::number(u.val[1]),
                                                              ScriptValue::number(u.val[2])});
                        ScriptValue r;
                        double sv[4] = {0, 0, 0, 0};
                        if (fb_script_eval(u.script, arg, t, r, &ctx) && fb_script_to_vec(r, sv, u.comps)) {
                            for (int k = 0; k < u.comps && k < 4; k++)
                                if (std::isfinite(sv[k])) u.val[k] = (float)sv[k];
                        }
                    }
                }
                lk.shader_passes.push_back(std::move(pl));
            }
            lk.shader = !lk.shader_passes.empty();
            break;
        }
        }
    }
}

/* Running-sum box blur (clamped edges) on premultiplied float RGBA canvas. */
static void fb_box_blur_h(const float *src, float *dst, int w, int h, int r) {
    if (r <= 0) {
        memcpy(dst, src, (size_t)w * (size_t)h * 4 * sizeof(float));
        return;
    }
    const double inv = 1.0 / (double)(2 * r + 1);
    for (int y = 0; y < h; y++) {
        const float *srow = src + (size_t)y * (size_t)w * 4;
        float *drow = dst + (size_t)y * (size_t)w * 4;
        double sum[4] = {0, 0, 0, 0};
        for (int k = -r; k <= r; k++) {
            int c = std::clamp(k, 0, w - 1);
            for (int ch = 0; ch < 4; ch++) sum[ch] += srow[(size_t)c * 4 + ch];
        }
        for (int x = 0; x < w; x++) {
            for (int ch = 0; ch < 4; ch++) drow[(size_t)x * 4 + ch] = (float)(sum[ch] * inv);
            int add = std::min(x + r + 1, w - 1), sub = std::max(x - r, 0);
            for (int ch = 0; ch < 4; ch++) sum[ch] += srow[(size_t)add * 4 + ch] - srow[(size_t)sub * 4 + ch];
        }
    }
}

static void fb_box_blur_v(const float *src, float *dst, int w, int h, int r) {
    if (r <= 0) {
        memcpy(dst, src, (size_t)w * (size_t)h * 4 * sizeof(float));
        return;
    }
    const double inv = 1.0 / (double)(2 * r + 1);
    for (int x = 0; x < w; x++) {
        double sum[4] = {0, 0, 0, 0};
        for (int k = -r; k <= r; k++) {
            int c = std::clamp(k, 0, h - 1);
            const float *p = src + ((size_t)c * (size_t)w + (size_t)x) * 4;
            for (int ch = 0; ch < 4; ch++) sum[ch] += p[ch];
        }
        for (int y = 0; y < h; y++) {
            float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int ch = 0; ch < 4; ch++) d[ch] = (float)(sum[ch] * inv);
            int add = std::min(y + r + 1, h - 1), sub = std::max(y - r, 0);
            const float *pa = src + ((size_t)add * (size_t)w + (size_t)x) * 4;
            const float *ps = src + ((size_t)sub * (size_t)w + (size_t)x) * 4;
            for (int ch = 0; ch < 4; ch++) sum[ch] += pa[ch] - ps[ch];
        }
    }
}

/* M3.2w directional blur: average 2r+1 bilinear taps along (dx,dy) pixel step (clamp-to-edge),
 * matching the GPU ps_blur shader sampling uv + dir * k. */
static void fb_dir_blur(const float *src, float *dst, int w, int h, double dx, double dy, int r) {
    if (r <= 0) {
        memcpy(dst, src, (size_t)w * (size_t)h * 4 * sizeof(float));
        return;
    }
    const double inv = 1.0 / (double)(2 * r + 1);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (int k = -r; k <= r; k++) {
                const double fx = std::clamp((double)x + dx * (double)k, 0.0, (double)(w - 1));
                const double fy = std::clamp((double)y + dy * (double)k, 0.0, (double)(h - 1));
                const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
                const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
                const double wx = fx - (double)x0, wy = fy - (double)y0;
                const float *p00 = src + ((size_t)y0 * (size_t)w + (size_t)x0) * 4;
                const float *p10 = src + ((size_t)y0 * (size_t)w + (size_t)x1) * 4;
                const float *p01 = src + ((size_t)y1 * (size_t)w + (size_t)x0) * 4;
                const float *p11 = src + ((size_t)y1 * (size_t)w + (size_t)x1) * 4;
                const double w00 = (1.0 - wx) * (1.0 - wy), w10 = wx * (1.0 - wy);
                const double w01 = (1.0 - wx) * wy, w11 = wx * wy;
                for (int ch = 0; ch < 4; ch++)
                    acc[ch] += p00[ch] * w00 + p10[ch] * w10 + p01[ch] * w01 + p11[ch] * w11;
            }
            float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int ch = 0; ch < 4; ch++) d[ch] = (float)(acc[ch] * inv);
        }
    }
}

static void fb_pixelate(const float *src, float *dst, int w, int h, int bx, int by) {
    bx = std::clamp(bx, 1, 64);
    by = std::clamp(by, 1, 64);
    for (int y = 0; y < h; y++) {
        const int sy = std::min((y / by) * by + by / 2, h - 1);
        for (int x = 0; x < w; x++) {
            const int sx = std::min((x / bx) * bx + bx / 2, w - 1);
            memcpy(dst + ((size_t)y * (size_t)w + (size_t)x) * 4, src + ((size_t)sy * (size_t)w + (size_t)sx) * 4,
                   4 * sizeof(float));
        }
    }
}

/* M3.3a chromatic aberration: sample R shifted radially outwards and B inwards by
 * (pixel - centre) * strength with bilinear clamp (matching GPU linear clamp sampling);
 * G stays at the pixel centre; alpha = max of the three sampled alphas. */
static void fb_chroma(const float *src, float *dst, int w, int h, double strength) {
    auto samp = [&](double fx, double fy, double out[4]) {
        fx = std::clamp(fx, 0.0, (double)(w - 1));
        fy = std::clamp(fy, 0.0, (double)(h - 1));
        const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
        const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const double wx = fx - (double)x0, wy = fy - (double)y0;
        const float *p00 = src + ((size_t)y0 * (size_t)w + (size_t)x0) * 4;
        const float *p10 = src + ((size_t)y0 * (size_t)w + (size_t)x1) * 4;
        const float *p01 = src + ((size_t)y1 * (size_t)w + (size_t)x0) * 4;
        const float *p11 = src + ((size_t)y1 * (size_t)w + (size_t)x1) * 4;
        const double w00 = (1.0 - wx) * (1.0 - wy), w10 = wx * (1.0 - wy);
        const double w01 = (1.0 - wx) * wy, w11 = wx * wy;
        for (int ch = 0; ch < 4; ch++)
            out[ch] = p00[ch] * w00 + p10[ch] * w10 + p01[ch] * w01 + p11[ch] * w11;
    };
    const double cx = (double)(w - 1) * 0.5, cy = (double)(h - 1) * 0.5;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const double dx = ((double)x - cx) * strength, dy = ((double)y - cy) * strength;
            double sr[4], sg[4], sb[4];
            samp((double)x + dx, (double)y + dy, sr);
            samp((double)x, (double)y, sg);
            samp((double)x - dx, (double)y - dy, sb);
            float *d = dst + ((size_t)y * (size_t)w + (size_t)x) * 4;
            d[0] = (float)sr[0];
            d[1] = (float)sg[1];
            d[2] = (float)sb[2];
            d[3] = (float)std::max(sr[3], std::max(sg[3], sb[3]));
        }
    }
}

/* Premultiplied RGBA texel sample at normalized (u,v) (nearest or bilinear, clamp-to-edge). */
static inline void fb_texel_premul(const uint8_t *trgba, int tw, int th, bool nearest, double u, double v,
                                   double &r, double &g, double &b, double &a) {
    if (nearest) {
        int tx = std::clamp((int)std::floor(u * tw), 0, tw - 1);
        int ty = std::clamp((int)std::floor(v * th), 0, th - 1);
        const uint8_t *p = trgba + ((size_t)ty * (size_t)tw + (size_t)tx) * 4;
        a = p[3] / 255.0;
        r = (p[0] / 255.0) * a;
        g = (p[1] / 255.0) * a;
        b = (p[2] / 255.0) * a;
        return;
    }
    const double fx = u * tw - 0.5, fy = v * th - 0.5;
    const double flx = std::floor(fx), fly = std::floor(fy);
    const double wx = fx - flx, wy = fy - fly;
    int ix0 = (int)flx, iy0 = (int)fly, ix1 = ix0 + 1, iy1 = iy0 + 1;
    ix0 = std::clamp(ix0, 0, tw - 1);
    ix1 = std::clamp(ix1, 0, tw - 1);
    iy0 = std::clamp(iy0, 0, th - 1);
    iy1 = std::clamp(iy1, 0, th - 1);
    const uint8_t *p00 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix0) * 4;
    const uint8_t *p10 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix1) * 4;
    const uint8_t *p01 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix0) * 4;
    const uint8_t *p11 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix1) * 4;
    const double w00 = (1 - wx) * (1 - wy), w10 = wx * (1 - wy), w01 = (1 - wx) * wy, w11 = wx * wy;
    const double a00 = p00[3] / 255.0, a10 = p10[3] / 255.0, a01 = p01[3] / 255.0, a11 = p11[3] / 255.0;
    r = (p00[0] * a00 * w00 + p10[0] * a10 * w10 + p01[0] * a01 * w01 + p11[0] * a11 * w11) / 255.0;
    g = (p00[1] * a00 * w00 + p10[1] * a10 * w10 + p01[1] * a01 * w01 + p11[1] * a11 * w11) / 255.0;
    b = (p00[2] * a00 * w00 + p10[2] * a10 * w10 + p01[2] * a01 * w01 + p11[2] * a11 * w11) / 255.0;
    a = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
}

/* ---- M3.5a/b 3D models: TRS transform, fixed pinhole camera, directional lighting ------------
 * Clean-room subset: camera at (0,0,-kM3CamDist) looking +z with focal = kM3CamDist so the
 * z=0 plane maps 1:1 to scene units (projected = world.xy * camDist / (z + camDist)). Each
 * part has its own TRS, material, light and ambient; triangles are shaded per vertex (smooth
 * when OBJ vn normals are present, otherwise flat face normals, double-sided toward the
 * camera), sorted back-to-front by centroid depth and blended premultiplied source-over in
 * both the CPU and GPU paths. */
constexpr double kM3CamDist = 200.0;
struct M3DrawTri {
    double sx[3], sy[3]; /* projected scene-unit positions */
    double u[3], v[3];
    double depth;        /* centroid camera-space distance (z + camDist) */
    float r[3], g[3], b[3]; /* M3.5b: per-vertex premultiplied colour = material * light * tint * alpha */
    float a;
    const Texture *tex;  /* part diffuse texture (null = white) */
};

static void fb_m3_rot(const double rot[3], double R[3][3]) {
    const double cx = std::cos(rot[0]), sx = std::sin(rot[0]);
    const double cy = std::cos(rot[1]), sy = std::sin(rot[1]);
    const double cz = std::cos(rot[2]), sz = std::sin(rot[2]);
    /* Rz * Ry * Rx */
    R[0][0] = cz * cy;
    R[0][1] = cz * sy * sx - sz * cx;
    R[0][2] = cz * sy * cx + sz * sx;
    R[1][0] = sz * cy;
    R[1][1] = sz * sy * sx + cz * cx;
    R[1][2] = sz * sy * cx - cz * sx;
    R[2][0] = -sy;
    R[2][1] = cy * sx;
    R[2][2] = cy * cx;
}

static bool fb_m3_project(const Layer &L, const Model3D &m, std::vector<M3DrawTri> &out_tris, double cr, double cg,
                          double cb, double alpha) {
    double R[3][3];
    fb_m3_rot(L.m3_rot, R);
    out_tris.clear();
    for (const Model3D::Part &part : m.parts) {
        double RP[3][3];
        fb_m3_rot(part.rot, RP);
        double Lw[3] = {part.light[0], part.light[1], part.light[2]};
        const double ll = std::sqrt(Lw[0] * Lw[0] + Lw[1] * Lw[1] + Lw[2] * Lw[2]);
        if (ll > 1e-9) {
            Lw[0] /= ll;
            Lw[1] /= ll;
            Lw[2] /= ll;
        }
        for (const Model3D::Tri &t : part.tris) {
            double w[3][3];
            bool behind = false;
            for (int k = 0; k < 3; k++) {
                /* part TRS: local * part.scale -> RP -> + part.pos */
                const double px = t.pos[k][0] * part.scale[0], py = t.pos[k][1] * part.scale[1],
                             pz = t.pos[k][2] * part.scale[2];
                const double qx = RP[0][0] * px + RP[0][1] * py + RP[0][2] * pz + part.pos[0];
                const double qy = RP[1][0] * px + RP[1][1] * py + RP[1][2] * pz + part.pos[1];
                const double qz = RP[2][0] * px + RP[2][1] * py + RP[2][2] * pz + part.pos[2];
                /* layer TRS: q * layer.scale -> R -> + layer.pos */
                const double lx = qx * L.m3_scale[0], ly = qy * L.m3_scale[1], lz = qz * L.m3_scale[2];
                w[k][0] = R[0][0] * lx + R[0][1] * ly + R[0][2] * lz + L.m3_pos[0];
                w[k][1] = R[1][0] * lx + R[1][1] * ly + R[1][2] * lz + L.m3_pos[1];
                w[k][2] = R[2][0] * lx + R[2][1] * ly + R[2][2] * lz + L.m3_pos[2];
                if (w[k][2] + kM3CamDist < 1.0) behind = true;
            }
            if (behind) continue;
            const double e1[3] = {w[1][0] - w[0][0], w[1][1] - w[0][1], w[1][2] - w[0][2]};
            const double e2[3] = {w[2][0] - w[0][0], w[2][1] - w[0][1], w[2][2] - w[0][2]};
            double fn[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                            e1[0] * e2[1] - e1[1] * e2[0]};
            const double nl = std::sqrt(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
            if (nl < 1e-12) continue;
            fn[0] /= nl;
            fn[1] /= nl;
            fn[2] /= nl;
            const double flip = fn[2] > 0.0 ? -1.0 : 1.0; /* double-sided: orient toward camera (-z) */
            M3DrawTri d;
            d.depth = 0.0;
            d.tex = part.tex.get();
            d.a = (float)alpha;
            for (int k = 0; k < 3; k++) {
                double nk[3] = {fn[0] * flip, fn[1] * flip, fn[2] * flip};
                if (t.has_n) {
                    /* rotate the part-space vertex normal into world space (rotation only) */
                    const double npx = t.nrm[k][0], npy = t.nrm[k][1], npz = t.nrm[k][2];
                    const double nqx = RP[0][0] * npx + RP[0][1] * npy + RP[0][2] * npz;
                    const double nqy = RP[1][0] * npx + RP[1][1] * npy + RP[1][2] * npz;
                    const double nqz = RP[2][0] * npx + RP[2][1] * npy + RP[2][2] * npz;
                    double nw[3] = {R[0][0] * nqx + R[0][1] * nqy + R[0][2] * nqz,
                                    R[1][0] * nqx + R[1][1] * nqy + R[1][2] * nqz,
                                    R[2][0] * nqx + R[2][1] * nqy + R[2][2] * nqz};
                    const double nlw = std::sqrt(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);
                    if (nlw > 1e-9) {
                        nw[0] /= nlw;
                        nw[1] /= nlw;
                        nw[2] /= nlw;
                    }
                    nk[0] = nw[0] * flip;
                    nk[1] = nw[1] * flip;
                    nk[2] = nw[2] * flip;
                }
                const double ndl = std::max(0.0, nk[0] * Lw[0] + nk[1] * Lw[1] + nk[2] * Lw[2]);
                const double light = std::clamp(part.ambient + (1.0 - part.ambient) * ndl, 0.0, 1.0);
                d.r[k] = (float)(std::clamp(part.color[0] * cr * light, 0.0, 1.0) * alpha);
                d.g[k] = (float)(std::clamp(part.color[1] * cg * light, 0.0, 1.0) * alpha);
                d.b[k] = (float)(std::clamp(part.color[2] * cb * light, 0.0, 1.0) * alpha);
                const double inv = kM3CamDist / (w[k][2] + kM3CamDist);
                d.sx[k] = w[k][0] * inv;
                d.sy[k] = w[k][1] * inv;
                d.u[k] = t.uv[k][0];
                d.v[k] = t.uv[k][1];
                d.depth += w[k][2];
            }
            d.depth = d.depth / 3.0 + kM3CamDist;
            out_tris.push_back(d);
        }
    }
    std::stable_sort(out_tris.begin(), out_tris.end(),
                     [](const M3DrawTri &a, const M3DrawTri &b) { return a.depth > b.depth; });
    return !out_tris.empty();
}

static void fb_raster_m3(const std::vector<M3DrawTri> &tris, float *canvas, int ow, int oh, double scene_left,
                         double scene_top, double cover) {
    for (const M3DrawTri &t : tris) {
        const double x0 = (t.sx[0] - scene_left) * cover, y0 = (scene_top - t.sy[0]) * cover;
        const double x1 = (t.sx[1] - scene_left) * cover, y1 = (scene_top - t.sy[1]) * cover;
        const double x2 = (t.sx[2] - scene_left) * cover, y2 = (scene_top - t.sy[2]) * cover;
        const double area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
        if (std::fabs(area) < 1e-12) continue;
        const uint8_t *trgba = t.tex ? t.tex->image_rgba(0) : nullptr;
        const int tw = t.tex ? t.tex->image_w(0) : 0, th = t.tex ? t.tex->image_h(0) : 0;
        const bool nearest = t.tex ? t.tex->nearest : true;
        const int ix0 = std::max(0, (int)std::floor(std::min(x0, std::min(x1, x2))));
        const int iy0 = std::max(0, (int)std::floor(std::min(y0, std::min(y1, y2))));
        const int ix1 = std::min(ow - 1, (int)std::ceil(std::max(x0, std::max(x1, x2))));
        const int iy1 = std::min(oh - 1, (int)std::ceil(std::max(y0, std::max(y1, y2))));
        for (int py = iy0; py <= iy1; py++) {
            for (int px = ix0; px <= ix1; px++) {
                const double cx = (double)px + 0.5, cy = (double)py + 0.5;
                const double w0 = ((x1 - cx) * (y2 - cy) - (x2 - cx) * (y1 - cy)) / area;
                const double w1 = ((x2 - cx) * (y0 - cy) - (x0 - cx) * (y2 - cy)) / area;
                const double w2 = 1.0 - w0 - w1;
                if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) continue;
                const double u = w0 * t.u[0] + w1 * t.u[1] + w2 * t.u[2];
                const double v = w0 * t.v[0] + w1 * t.v[1] + w2 * t.v[2];
                const double rr = w0 * t.r[0] + w1 * t.r[1] + w2 * t.r[2];
                const double gg = w0 * t.g[0] + w1 * t.g[1] + w2 * t.g[2];
                const double bb = w0 * t.b[0] + w1 * t.b[1] + w2 * t.b[2];
                double sr = 1.0, sg = 1.0, sb = 1.0, sa = 1.0;
                if (trgba) fb_texel_premul(trgba, tw, th, nearest, u, v, sr, sg, sb, sa);
                const double fr = sr * rr, fg = sg * gg, fb = sb * bb, fa = sa * t.a;
                float *dst = canvas + ((size_t)py * (size_t)ow + (size_t)px) * 4;
                const float inv = (float)(1.0 - fa);
                dst[0] = (float)(fr + dst[0] * inv);
                dst[1] = (float)(fg + dst[1] * inv);
                dst[2] = (float)(fb + dst[2] * inv);
                dst[3] = (float)(fa + dst[3] * inv);
            }
        }
    }
}

/* Composites cached layers over the clear color, premultiplied source-over. */
/* M3.3b: records the output view size and derives cursorWorldPosition from the host-fed
 * cursorScreenPosition using the same cover-fit mapping as layer rendering. */
static void fb_scene_set_view(FbScene &sc, double out_w, double out_h) {
    if (!(out_w > 0.0) || !(out_h > 0.0)) return;
    sc.view_w = out_w;
    sc.view_h = out_h;
    const double cover = std::max(out_w / sc.ortho_w, out_h / sc.ortho_h);
    const double scene_left = sc.ortho_w * 0.5 - (out_w / cover) * 0.5;
    const double scene_top = sc.ortho_h * 0.5 + (out_h / cover) * 0.5;
    sc.input_world_x = scene_left + sc.input_screen_x / cover;
    sc.input_world_y = scene_top - sc.input_screen_y / cover;
}

static int32_t fb_compose_scene(FbScene &sc, double nx, double ny, uint8_t *out, int ow, int oh) {
    if (!out || ow <= 0 || oh <= 0) return -1;
    if ((uint64_t)ow * (uint64_t)oh > 64ull * 1024 * 1024) return -1;
    if (!std::isfinite(nx)) nx = 0.0;
    if (!std::isfinite(ny)) ny = 0.0;
    nx = std::clamp(nx, -0.5, 0.5);
    ny = std::clamp(ny, -0.5, 0.5);
    double cx = nx, cy = ny;
    if (sc.cam_delay > 0.0) {
        /* cameraparallaxdelay = lag time constant in seconds (exponential smoothing). */
        double now = fb_mono_ms();
        if (!sc.have_smooth) {
            sc.smooth_x = nx;
            sc.smooth_y = ny;
            sc.have_smooth = true;
        } else {
            double dt = std::clamp(now - sc.last_ms, 0.0, 250.0);
            double a = 1.0 - std::exp(-dt / (sc.cam_delay * 1000.0));
            sc.smooth_x += (nx - sc.smooth_x) * a;
            sc.smooth_y += (ny - sc.smooth_y) * a;
        }
        sc.last_ms = now;
        cx = sc.smooth_x;
        cy = sc.smooth_y;
    } else {
        sc.have_smooth = false;
    }
    const size_t npix = (size_t)ow * (size_t)oh;
    std::vector<float> &canvas = sc.canvas;
    canvas.resize(npix * 4);
    for (size_t i = 0; i < npix; i++) {
        canvas[i * 4 + 0] = (float)sc.clear_r;
        canvas[i * 4 + 1] = (float)sc.clear_g;
        canvas[i * 4 + 2] = (float)sc.clear_b;
        canvas[i * 4 + 3] = 1.0f;
    }
    const double cover = std::max((double)ow / sc.ortho_w, (double)oh / sc.ortho_h);
    const double vis_w = (double)ow / cover, vis_h = (double)oh / cover;
    const double scene_left = sc.ortho_w * 0.5 - vis_w * 0.5;
    const double scene_top = sc.ortho_h * 0.5 + vis_h * 0.5;

    fb_scene_set_view(sc, (double)ow, (double)oh);
    fb_build_eval(sc);
    fb_cursor_events(sc, sc.anim_time);
    const std::vector<Layer> &layers_now = sc.animated ? sc.eval_layers : sc.layers;

    /* Rasterizes one layer (quad, sprite frame, tint/alpha, scroll) over dst_canvas. */
    auto raster_layer = [&](const Layer &L, float *dst_canvas, const LayerLook &look) {
        /* Cursor parallax: shift the composed world translation for layers with a non-zero
         * parallaxDepth; layers without it (0, 0) never move. */
        double off_x = 0.0, off_y = 0.0;
        fb_parallax_offset(sc, L, cx, cy, off_x, off_y);
        Mat2 W = L.world;
        W.tx += off_x;
        W.ty += off_y;
        if (!fb_mat_finite(W)) return;
        const double det = W.a * W.d - W.b * W.c;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) return;
        const double hw = L.w * 0.5, hh = L.h * 0.5;
        const double cdx[4] = {-hw, hw, hw, -hw};
        const double cdy[4] = {-hh, -hh, hh, hh};
        double minx = 1e300, maxx = -1e300, miny = 1e300, maxy = -1e300;
        for (int k = 0; k < 4; k++) {
            double sxp = W.a * cdx[k] + W.b * cdy[k] + W.tx;
            double syp = W.c * cdx[k] + W.d * cdy[k] + W.ty;
            double pxf = (sxp - scene_left) * cover;
            double pyf = (scene_top - syp) * cover;
            minx = std::min(minx, pxf);
            maxx = std::max(maxx, pxf);
            miny = std::min(miny, pyf);
            maxy = std::max(maxy, pyf);
        }
        double fx0 = std::floor(minx) - 1.0, fx1 = std::ceil(maxx) + 1.0;
        double fy0 = std::floor(miny) - 1.0, fy1 = std::ceil(maxy) + 1.0;
        if (!(fx1 > 0) || !(fy1 > 0) || !(fx0 < ow) || !(fy0 < oh)) return;
        int x0 = (int)std::max(0.0, fx0);
        int x1 = (int)std::min((double)ow, fx1);
        int y0 = (int)std::max(0.0, fy0);
        int y1 = (int)std::min((double)oh, fy1);
        if (x0 >= x1 || y0 >= y1) return;

        const double inv_det = 1.0 / det;
        const double ia = W.d * inv_det, ib = -W.b * inv_det;
        const double ic = -W.c * inv_det, id = W.a * inv_det;
        const double itx = -(ia * W.tx + ib * W.ty);
        const double ity = -(ic * W.tx + id * W.ty);
        const bool solid = (L.kind == LayerKind::Solid);
        const Texture *tex = solid ? nullptr : L.tex.get();
        if (!solid && (!tex || tex->w <= 0 || tex->h <= 0)) return;
        int img_idx = 0;
        double sp_u0 = 0.0, sp_v0 = 0.0, sp_ax = 1.0, sp_ay = 0.0, sp_bx = 0.0, sp_by = 1.0;
        if (!solid && L.sprite && !tex->frames.empty()) {
            int fi = fb_sprite_frame_at(*tex, sc.anim_time);
            if (fi >= 0 && fi < (int)tex->frames.size()) {
                const TexFrame &fr = tex->frames[(size_t)fi];
                if (tex->valid_image(fr.image)) {
                    img_idx = fr.image;
                    sp_u0 = fr.u0;
                    sp_v0 = fr.v0;
                    sp_ax = fr.ax;
                    sp_ay = fr.ay;
                    sp_bx = fr.bx;
                    sp_by = fr.by;
                }
            }
        }
        const int tw = solid ? 0 : tex->image_w(img_idx), th = solid ? 0 : tex->image_h(img_idx);
        const uint8_t *trgba = solid ? nullptr : tex->image_rgba(img_idx);
        if (!solid && (!trgba || tw <= 0 || th <= 0)) return;
        const bool nearest = solid ? true : tex->nearest;
        const double br = std::clamp(L.brightness, 0.0, 1.0);
        const double cr = std::clamp(L.cr * br * look.tint_r, 0.0, 1.0);
        const double cg = std::clamp(L.cg * br * look.tint_g, 0.0, 1.0);
        const double cb = std::clamp(L.cb * br * look.tint_b, 0.0, 1.0);
        const double la = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * look.alpha_mul, 0.0, 1.0);

        for (int y = y0; y < y1; y++) {
            const double sy_s = scene_top - (y + 0.5) / cover;
            float *row = dst_canvas + ((size_t)y * (size_t)ow) * 4;
            for (int x = x0; x < x1; x++) {
                const double sx_s = scene_left + (x + 0.5) / cover;
                const double lx = ia * sx_s + ib * sy_s + itx;
                const double ly = ic * sx_s + id * sy_s + ity;
                const double u = lx / L.w + 0.5;
                const double v = 0.5 - ly / L.h;
                if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) continue;
                double sr, sg, sb, sa;
                if (solid) {
                    sr = cr * la;
                    sg = cg * la;
                    sb = cb * la;
                    sa = la;
                    fb_xf_premul(look.xf, look.post, sr, sg, sb, sa);
                } else {
                    /* TEXS sprite frame: map the quad's (u,v) through the frame's corner and
                     * edge vectors into image UV space (identity for plain textures), then the
                     * scroll effect's UV affine (wrapped for repeat). */
                    double su = sp_u0 + sp_ax * u + sp_bx * v;
                    double sv = sp_v0 + sp_ay * u + sp_by * v;
                    if (look.has_scroll) {
                        su = su * look.u_scale + look.u_add;
                        sv = sv * look.v_scale + look.v_add;
                        su -= std::floor(su);
                        sv -= std::floor(sv);
                    }
                    double pr, pg, pb, pa;
                    if (nearest) {
                        int tx = (int)std::floor(su * tw);
                        int ty = (int)std::floor(sv * th);
                        if (tx >= tw) tx = tw - 1;
                        if (ty >= th) ty = th - 1;
                        if (tx < 0) tx = 0;
                        if (ty < 0) ty = 0;
                        const uint8_t *p = trgba + ((size_t)ty * (size_t)tw + (size_t)tx) * 4;
                        pa = p[3] / 255.0;
                        pr = (p[0] / 255.0) * pa;
                        pg = (p[1] / 255.0) * pa;
                        pb = (p[2] / 255.0) * pa;
                    } else {
                        const double fx = su * tw - 0.5, fy = sv * th - 0.5;
                        const double flx = std::floor(fx), fly = std::floor(fy);
                        const double wx = fx - flx, wy = fy - fly;
                        int ix0 = (int)flx, iy0 = (int)fly;
                        int ix1 = ix0 + 1, iy1 = iy0 + 1;
                        if (look.has_scroll) {
                            /* Scroll repeats: bilinear footprint wraps across the texture edge. */
                            ix0 = ((ix0 % tw) + tw) % tw;
                            ix1 = ((ix1 % tw) + tw) % tw;
                            iy0 = ((iy0 % th) + th) % th;
                            iy1 = ((iy1 % th) + th) % th;
                        } else {
                            if (ix0 < 0) ix0 = 0;
                            if (ix0 > tw - 1) ix0 = tw - 1;
                            if (ix1 < 0) ix1 = 0;
                            if (ix1 > tw - 1) ix1 = tw - 1;
                            if (iy0 < 0) iy0 = 0;
                            if (iy0 > th - 1) iy0 = th - 1;
                            if (iy1 < 0) iy1 = 0;
                            if (iy1 > th - 1) iy1 = th - 1;
                        }
                        const uint8_t *p00 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix0) * 4;
                        const uint8_t *p10 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix1) * 4;
                        const uint8_t *p01 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix0) * 4;
                        const uint8_t *p11 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix1) * 4;
                        const double w00 = (1 - wx) * (1 - wy), w10 = wx * (1 - wy);
                        const double w01 = (1 - wx) * wy, w11 = wx * wy;
                        const double a00 = p00[3] / 255.0, a10 = p10[3] / 255.0;
                        const double a01 = p01[3] / 255.0, a11 = p11[3] / 255.0;
                        pr = (p00[0] * a00 * w00 + p10[0] * a10 * w10 + p01[0] * a01 * w01 + p11[0] * a11 * w11) / 255.0;
                        pg = (p00[1] * a00 * w00 + p10[1] * a10 * w10 + p01[1] * a01 * w01 + p11[1] * a11 * w11) / 255.0;
                        pb = (p00[2] * a00 * w00 + p10[2] * a10 * w10 + p01[2] * a01 * w01 + p11[2] * a11 * w11) / 255.0;
                        pa = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
                    }
                    sr = pr * cr * la;
                    sg = pg * cg * la;
                    sb = pb * cb * la;
                    sa = pa * la;
                    fb_xf_premul(look.xf, look.post, sr, sg, sb, sa);
                }
                if (sa <= 0.0) continue;
                const float inv = (float)(1.0 - sa);
                float *dst = row + (size_t)x * 4;
                dst[0] = (float)(sr + dst[0] * inv);
                dst[1] = (float)(sg + dst[1] * inv);
                dst[2] = (float)(sb + dst[2] * inv);
                dst[3] = (float)(sa + dst[3] * inv);
            }
        }
    };

    /* Renders a particle layer's alive particles and child systems (premultiplied sprites). */
    auto raster_particles = [&](const Layer &L, ParticleSystem &ps, const LayerLook &look) {
        std::map<std::string, ScriptValue> ctx_lp, ctx_sp;
        ScriptCtx pctx = fb_make_script_ctx(sc, L, sc.anim_time, ctx_lp, ctx_sp);
        fb_p_advance_to(ps, sc.anim_time, &pctx);
        double off_x = 0.0, off_y = 0.0;
        fb_parallax_offset(sc, L, cx, cy, off_x, off_y);
        Mat2 Wroot = L.world;
        Wroot.tx += off_x;
        Wroot.ty += off_y;
        if (ps.world_space) Wroot = Mat2();
        if (!fb_mat_finite(Wroot)) return;
        const double lbr = std::clamp(L.brightness, 0.0, 1.0);
        const double lr = std::clamp(L.cr * lbr * look.tint_r, 0.0, 1.0);
        const double lg = std::clamp(L.cg * lbr * look.tint_g, 0.0, 1.0);
        const double lb = std::clamp(L.cb * lbr * look.tint_b, 0.0, 1.0);
        const double la = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * look.alpha_mul, 0.0, 1.0);
        auto render_sys = [&](auto &&self, ParticleSystem &sys, const Mat2 &X) -> void {
            Mat2 W = fb_mat_mul(Wroot, X);
            if (fb_mat_finite(W) && sys.tex && sys.tex->w > 0) {
                const double det = W.a * W.d - W.b * W.c;
                if (std::isfinite(det) && std::fabs(det) >= 1e-12) {
                    const double inv_det = 1.0 / det;
                    const double ia = W.d * inv_det, ib = -W.b * inv_det;
                    const double ic = -W.c * inv_det, id = W.a * inv_det;
                    const double itx = -(ia * W.tx + ib * W.ty);
                    const double ity = -(ic * W.tx + id * W.ty);
                    for (const ParticleAlive &pt : sys.parts) {
                        if (!pt.alive) continue;
                        ParticleLook pl;
                        fb_p_look(sys, pt, pl);
                        const double alpha = pl.alpha * la;
                        if (alpha <= 0.0 || pl.size <= 0.0) continue;
                        const double r = pl.r * lr, g = pl.g * lg, b = pl.b * lb;
                        int img_idx = 0;
                        double fu0 = 0, fv0 = 0, fax = 1, fay = 0, fbx = 0, fby = 1;
                        if (!sys.tex->frames.empty()) {
                            const TexFrame &fr = sys.tex->frames[(size_t)pl.frame];
                            if (!sys.tex->valid_image(fr.image)) continue;
                            img_idx = fr.image;
                            fu0 = fr.u0;
                            fv0 = fr.v0;
                            fax = fr.ax;
                            fay = fr.ay;
                            fbx = fr.bx;
                            fby = fr.by;
                        }
                        const int tw = sys.tex->image_w(img_idx), th = sys.tex->image_h(img_idx);
                        const uint8_t *trgba = sys.tex->image_rgba(img_idx);
                        if (!trgba || tw <= 0 || th <= 0) continue;
                        const bool nearest = sys.tex->nearest;
                        auto draw_quad = [&](double qx, double qy, double qw, double ql, double qrot) {
                            if (qw <= 0.0 || ql <= 0.0) return;
                            const double half_w = qw * 0.5, half_h = ql * 0.5;
                            const double ca = std::cos(qrot), sa = std::sin(qrot);
                            double minx = 1e300, maxx = -1e300, miny = 1e300, maxy = -1e300;
                            for (int k = 0; k < 4; k++) {
                                double ddx = ((k == 0 || k == 3) ? -half_w : half_w);
                                double ddy = (k < 2) ? half_h : -half_h;
                                double lx = qx + ca * ddx - sa * ddy;
                                double ly = qy + sa * ddx + ca * ddy;
                                double sx = W.a * lx + W.b * ly + W.tx;
                                double sy = W.c * lx + W.d * ly + W.ty;
                                double pxf = (sx - scene_left) * cover, pyf = (scene_top - sy) * cover;
                                minx = std::min(minx, pxf);
                                maxx = std::max(maxx, pxf);
                                miny = std::min(miny, pyf);
                                maxy = std::max(maxy, pyf);
                            }
                            int px0 = std::max(0, (int)std::floor(minx) - 1), px1 = std::min(ow, (int)std::ceil(maxx) + 1);
                            int py0 = std::max(0, (int)std::floor(miny) - 1), py1 = std::min(oh, (int)std::ceil(maxy) + 1);
                            if (px0 >= px1 || py0 >= py1) return;
                            for (int y = py0; y < py1; y++) {
                                const double sy_s = scene_top - (y + 0.5) / cover;
                                float *row = canvas.data() + ((size_t)y * (size_t)ow) * 4;
                                for (int x = px0; x < px1; x++) {
                                    const double sx_s = scene_left + (x + 0.5) / cover;
                                    const double lx = ia * sx_s + ib * sy_s + itx;
                                    const double ly = ic * sx_s + id * sy_s + ity;
                                    const double dxl = lx - qx, dyl = ly - qy;
                                    const double rx = ca * dxl + sa * dyl;
                                    const double ry = -sa * dxl + ca * dyl;
                                    const double u = rx / qw + 0.5;
                                    const double v = 0.5 - ry / ql;
                                    if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) continue;
                                    const double su = fu0 + fax * u + fbx * v;
                                    const double sv = fv0 + fay * u + fby * v;
                                    double pr, pg, pb, pa;
                                    if (nearest) {
                                        int tx = std::clamp((int)std::floor(su * tw), 0, tw - 1);
                                        int ty = std::clamp((int)std::floor(sv * th), 0, th - 1);
                                        const uint8_t *p = trgba + ((size_t)ty * (size_t)tw + (size_t)tx) * 4;
                                        pa = p[3] / 255.0;
                                        pr = (p[0] / 255.0) * pa;
                                        pg = (p[1] / 255.0) * pa;
                                        pb = (p[2] / 255.0) * pa;
                                    } else {
                                        const double fx = su * tw - 0.5, fy = sv * th - 0.5;
                                        const double flx = std::floor(fx), fly = std::floor(fy);
                                        const double wx = fx - flx, wy = fy - fly;
                                        int ix0 = (int)flx, iy0 = (int)fly, ix1 = ix0 + 1, iy1 = iy0 + 1;
                                        ix0 = std::clamp(ix0, 0, tw - 1);
                                        ix1 = std::clamp(ix1, 0, tw - 1);
                                        iy0 = std::clamp(iy0, 0, th - 1);
                                        iy1 = std::clamp(iy1, 0, th - 1);
                                        const uint8_t *p00 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix0) * 4;
                                        const uint8_t *p10 = trgba + ((size_t)iy0 * (size_t)tw + (size_t)ix1) * 4;
                                        const uint8_t *p01 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix0) * 4;
                                        const uint8_t *p11 = trgba + ((size_t)iy1 * (size_t)tw + (size_t)ix1) * 4;
                                        const double w00 = (1 - wx) * (1 - wy), w10 = wx * (1 - wy);
                                        const double w01 = (1 - wx) * wy, w11 = wx * wy;
                                        const double a00 = p00[3] / 255.0, a10 = p10[3] / 255.0;
                                        const double a01 = p01[3] / 255.0, a11 = p11[3] / 255.0;
                                        pr = (p00[0] * a00 * w00 + p10[0] * a10 * w10 + p01[0] * a01 * w01 + p11[0] * a11 * w11) / 255.0;
                                        pg = (p00[1] * a00 * w00 + p10[1] * a10 * w10 + p01[1] * a01 * w01 + p11[1] * a11 * w11) / 255.0;
                                        pb = (p00[2] * a00 * w00 + p10[2] * a10 * w10 + p01[2] * a01 * w01 + p11[2] * a11 * w11) / 255.0;
                                        pa = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
                                    }
                                    double sr = pr * r * alpha, sg = pg * g * alpha, sb = pb * b * alpha,
                                           sa2 = pa * alpha;
                                    if (sa2 <= 0.0) continue;
                                    fb_xf_premul(look.xf, look.post, sr, sg, sb, sa2);
                                    float *dst = row + (size_t)x * 4;
                                    if (sys.additive) {
                                        dst[0] += (float)sr;
                                        dst[1] += (float)sg;
                                        dst[2] += (float)sb;
                                    } else {
                                        const float inv = (float)(1.0 - sa2);
                                        dst[0] = (float)(sr + dst[0] * inv);
                                        dst[1] = (float)(sg + dst[1] * inv);
                                        dst[2] = (float)(sb + dst[2] * inv);
                                        dst[3] = (float)(sa2 + dst[3] * inv);
                                    }
                                }
                            }
                        };
                        if (sys.renderer_kind == 2) {
                            const double cutoff = pt.age - sys.trail_length;
                            int first = 0;
                            while (first + 1 < pt.hist_count && pt.hist[first].t < cutoff) first++;
                            for (int hi = first + 1; hi < pt.hist_count; hi++) {
                                const double x0 = pt.hist[hi - 1].x, y0 = pt.hist[hi - 1].y;
                                const double x1 = pt.hist[hi].x, y1 = pt.hist[hi].y;
                                const double dx = x1 - x0, dy = y1 - y0;
                                const double len = std::hypot(dx, dy);
                                if (len < 1e-9) continue;
                                draw_quad((x0 + x1) * 0.5 + pl.dx, (y0 + y1) * 0.5 + pl.dy, pl.size, len,
                                          std::atan2(-dx, dy));
                            }
                        } else {
                            draw_quad(pt.px + pl.dx, pt.py + pl.dy, pl.size, pl.len, pl.rot);
                        }
                    }
                }
            }
            for (const ParticleChild &c : sys.children) {
                if (c.sys) self(self, *c.sys, fb_p_child_xf(c, X));
            }
        };
        render_sys(render_sys, ps, Mat2());
    };

    /* M3.2n: rasterizes a skinned .mdl puppet mesh (textured triangles, premultiplied over). */
    auto raster_puppet = [&](const Layer &L, float *dst_canvas, const LayerLook &look) {
        if (!L.puppet) return;
        const Texture *tex = L.tex.get();
        if (!tex || !tex->valid_image(0)) return;
        const uint8_t *trgba = tex->image_rgba(0);
        const int tw = tex->image_w(0), th = tex->image_h(0);
        if (!trgba || tw <= 0 || th <= 0) return;
        double off_x = 0.0, off_y = 0.0;
        fb_parallax_offset(sc, L, cx, cy, off_x, off_y);
        Mat2 W = L.world;
        W.tx += off_x;
        W.ty += off_y;
        if (!fb_mat_finite(W)) return;
        const double br = std::clamp(L.brightness, 0.0, 1.0);
        const double cr = std::clamp(L.cr * br * look.tint_r, 0.0, 1.0);
        const double cg = std::clamp(L.cg * br * look.tint_g, 0.0, 1.0);
        const double cb = std::clamp(L.cb * br * look.tint_b, 0.0, 1.0);
        const double la = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * look.alpha_mul, 0.0, 1.0);
        if (la <= 0.0) return;
        const std::vector<PuppetVertex> &vs = L.puppet->verts;
        const bool has_pose = L.pose && L.pose->vx.size() == vs.size() && L.pose->vy.size() == vs.size();
        /* Rasterizes one textured triangle list with barycentric UV interpolation; positions come
         * from the per-frame pose when available (animated) or the rest vertex arrays. */
        auto draw_mesh = [&](const std::vector<uint32_t> &ix, auto &&getx, auto &&gety, auto &&getu, auto &&getv,
                             const Texture *ctex, double alpha_mul) {
            if (!ctex || !ctex->valid_image(0) || alpha_mul <= 0.0) return;
            const uint8_t *crgba = ctex->image_rgba(0);
            const int ctw = ctex->image_w(0), cth = ctex->image_h(0);
            if (!crgba || ctw <= 0 || cth <= 0) return;
            const double la_eff = la * alpha_mul;
            for (size_t ti = 0; ti + 2 < ix.size(); ti += 3) {
                const uint32_t i0 = ix[ti], i1 = ix[ti + 1], i2 = ix[ti + 2];
                auto proj = [&](uint32_t vi, double &px, double &py) {
                    const double gx = getx(vi), gy = gety(vi);
                    const double sx = W.a * gx + W.b * gy + W.tx;
                    const double sy = W.c * gx + W.d * gy + W.ty;
                    px = (sx - scene_left) * cover;
                    py = (scene_top - sy) * cover;
                };
                double ax = 0, ay = 0, bx = 0, by = 0, cx2 = 0, cy2 = 0;
                proj(i0, ax, ay);
                proj(i1, bx, by);
                proj(i2, cx2, cy2);
                const double det = (bx - ax) * (cy2 - ay) - (cx2 - ax) * (by - ay);
                if (!std::isfinite(det) || std::fabs(det) < 1e-9) continue;
                const double inv = 1.0 / det;
                const double u0 = getu(i0), v0 = getv(i0), u1 = getu(i1), v1 = getv(i1), u2 = getu(i2), v2 = getv(i2);
                const int px0 = std::max(0, (int)std::floor(std::min({ax, bx, cx2})));
                const int px1 = std::min(ow, (int)std::ceil(std::max({ax, bx, cx2})));
                const int py0 = std::max(0, (int)std::floor(std::min({ay, by, cy2})));
                const int py1 = std::min(oh, (int)std::ceil(std::max({ay, by, cy2})));
                if (px0 >= px1 || py0 >= py1) continue;
                for (int y = py0; y < py1; y++) {
                    const double sy = (double)y + 0.5;
                    float *row = dst_canvas + ((size_t)y * (size_t)ow) * 4;
                    for (int x = px0; x < px1; x++) {
                        const double sx = (double)x + 0.5;
                        const double w0 = ((bx - sx) * (cy2 - sy) - (cx2 - sx) * (by - sy)) * inv;
                        const double w1 = ((cx2 - sx) * (ay - sy) - (ax - sx) * (cy2 - sy)) * inv;
                        const double w2 = 1.0 - w0 - w1;
                        if (w0 < -1e-6 || w1 < -1e-6 || w2 < -1e-6) continue;
                        const double u = w0 * u0 + w1 * u1 + w2 * u2;
                        const double v = w0 * v0 + w1 * v1 + w2 * v2;
                        if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;
                        double sr = 0, sg = 0, sb = 0, sa = 0;
                        fb_texel_premul(crgba, ctw, cth, ctex->nearest, u, v, sr, sg, sb, sa);
                        if (sa <= 0.0) continue;
                        double outa = sa * la_eff;
                        double fr = sr * cr * la_eff, fg = sg * cg * la_eff, fb = sb * cb * la_eff;
                        fb_xf_premul(look.xf, look.post, fr, fg, fb, outa);
                        float *dst = row + (size_t)x * 4;
                        const float invf = (float)(1.0 - outa);
                        dst[0] = (float)(fr + dst[0] * invf);
                        dst[1] = (float)(fg + dst[1] * invf);
                        dst[2] = (float)(fb + dst[2] * invf);
                        dst[3] = (float)(outa + dst[3] * invf);
                    }
                }
            }
        };
        auto px = [&](uint32_t vi) { return has_pose ? (double)L.pose->vx[vi] : (double)vs[vi].x; };
        auto py = [&](uint32_t vi) { return has_pose ? (double)L.pose->vy[vi] : (double)vs[vi].y; };
        draw_mesh(L.puppet->indices, px, py, [&](uint32_t vi) { return (double)vs[vi].u; },
                  [&](uint32_t vi) { return (double)vs[vi].v; }, tex, 1.0);
        /* M3.2r: channel submeshes composited over the primary mesh weighted by MDLA extra tracks. */
        for (size_t ci = 0; L.pose && ci < L.puppet->channels.size() && ci < L.pose->ch_weight.size(); ci++) {
            const PuppetChannelMesh &ch = L.puppet->channels[ci];
            const double cw = L.pose->ch_weight[ci];
            if (cw <= 1e-4 || !ch.tex) continue;
            const bool ch_pose = ci < L.pose->ch_vx.size() && L.pose->ch_vx[ci].size() == ch.verts.size() &&
                                 L.pose->ch_vy[ci].size() == ch.verts.size();
            draw_mesh(ch.indices,
                      [&](uint32_t vi) { return ch_pose ? (double)L.pose->ch_vx[ci][vi] : (double)ch.verts[vi].x; },
                      [&](uint32_t vi) { return ch_pose ? (double)L.pose->ch_vy[ci][vi] : (double)ch.verts[vi].y; },
                      [&](uint32_t vi) { return (double)ch.verts[vi].u; },
                      [&](uint32_t vi) { return (double)ch.verts[vi].v; }, ch.tex.get(), cw);
        }
    };

    for (const Layer &L : layers_now) {
        if (L.kind == LayerKind::Image && L.tex && L.tex->is_video) fb_video_tex_update(*L.tex, sc.anim_time);
        if (L.skip) continue;
        if (L.w <= 0 || L.h <= 0) continue;
        LayerLook look;
        fb_layer_look(sc, L, sc.anim_time, look);
        if (L.kind == LayerKind::Particle) {
            if (L.particle) raster_particles(L, *L.particle, look);
            continue;
        }
        if (L.kind == LayerKind::Puppet) {
            raster_puppet(L, canvas.data(), look);
            continue;
        }
        if (L.kind == LayerKind::Model) {
            /* M3.5a: 3D model drawn directly over the canvas (no 2D effects pipeline). */
            if (!L.model3d) continue;
            const double mbr = std::clamp(L.brightness, 0.0, 1.0);
            const double mla = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * look.alpha_mul, 0.0, 1.0);
            const double mcr = std::clamp(L.cr * mbr * look.tint_r, 0.0, 1.0);
            const double mcg = std::clamp(L.cg * mbr * look.tint_g, 0.0, 1.0);
            const double mcb = std::clamp(L.cb * mbr * look.tint_b, 0.0, 1.0);
            std::vector<M3DrawTri> mtris;
            if (fb_m3_project(L, *L.model3d, mtris, mcr, mcg, mcb, mla))
                fb_raster_m3(mtris, canvas.data(), ow, oh, scene_left, scene_top, cover);
            continue;
        }
        int brx = 0, bry = 0, bdir = 0;
        double bdx = 0.0, bdy = 0.0;
        if (look.has_blur) {
            if (look.blur_dir) {
                bdir = look.blur_radius;
                bdx = look.blur_dx;
                bdy = look.blur_dy;
            } else {
                brx = std::clamp((int)std::llround(look.blur_x * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
                bry = std::clamp((int)std::llround(look.blur_y * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
            }
        }
        const bool do_px = look.pixelate && (look.pixel_bx > 1 || look.pixel_by > 1);
        const bool do_chroma = look.chroma && look.chroma_strength > 0.0;
        const bool do_shader = look.shader && !look.shader_passes.empty();
        if (brx == 0 && bry == 0 && bdir == 0 && !look.glow && !do_px && !do_chroma && !do_shader) {
            raster_layer(L, canvas.data(), look);
            continue;
        }
        /* Blur: render the layer alone (premultiplied), box blur H+V or directional blur,
         * composite over canvas. ponytail: full-canvas float scratch per FbScene (~60 MB each
         * at 2560x1440), only allocated for scenes with an active blur effect. */
        if (sc.blur_a.size() != npix * 4) sc.blur_a.assign(npix * 4, 0.0f);
        if (sc.blur_b.size() != npix * 4) sc.blur_b.assign(npix * 4, 0.0f);
        std::fill(sc.blur_a.begin(), sc.blur_a.end(), 0.0f);
        LayerLook blur_look = look;
        if (look.glow && look.glow_bright_pass) {
            blur_look.post.bright_pass = true;
            blur_look.post.threshold = look.glow_threshold;
        }
        raster_layer(L, sc.blur_a.data(), blur_look);
        const float *result = nullptr;
        if (do_px) {
            fb_pixelate(sc.blur_a.data(), sc.blur_b.data(), ow, oh, look.pixel_bx, look.pixel_by);
            result = sc.blur_b.data();
        } else if (do_chroma) {
            fb_chroma(sc.blur_a.data(), sc.blur_b.data(), ow, oh, look.chroma_strength);
            result = sc.blur_b.data();
        } else if (do_shader) {
            /* M3.4c: chain of custom shader passes, ping-ponging between blur_a and blur_b. */
            const int np = (int)look.shader_passes.size();
            for (int pi = 0; pi < np; pi++) {
                const float *psrc = (pi % 2 == 0) ? sc.blur_a.data() : sc.blur_b.data();
                float *pdst = (pi % 2 == 0) ? sc.blur_b.data() : sc.blur_a.data();
                const ShaderPassLook &pl = look.shader_passes[(size_t)pi];
                fb_shaderfx_apply_cpu(psrc, pdst, ow, oh, *pl.fx, &pl.uniforms);
            }
            result = (np % 2 == 0) ? sc.blur_a.data() : sc.blur_b.data();
        } else if (bdir > 0) {
            fb_dir_blur(sc.blur_a.data(), sc.blur_b.data(), ow, oh, bdx, bdy, bdir);
            result = sc.blur_b.data();
        } else {
            fb_box_blur_h(sc.blur_a.data(), sc.blur_b.data(), ow, oh, brx);
            fb_box_blur_v(sc.blur_b.data(), sc.blur_a.data(), ow, oh, bry);
            result = sc.blur_a.data();
        }
        if (look.glow) {
            /* M3.2x glow: add the blurred copy (scaled by intensity) over the canvas, then draw
             * the sharp layer on top. */
            const double gi = std::clamp(look.glow_intensity, 0.0, 8.0);
            for (size_t i = 0; i < npix; i++) {
                const float *s = result + i * 4;
                float *d = canvas.data() + i * 4;
                d[0] += (float)(s[0] * gi);
                d[1] += (float)(s[1] * gi);
                d[2] += (float)(s[2] * gi);
            }
            raster_layer(L, canvas.data(), look);
            continue;
        }
        for (size_t i = 0; i < npix; i++) {
            const float *s = result + i * 4;
            float *d = canvas.data() + i * 4;
            const float inv = 1.0f - s[3];
            d[0] = s[0] + d[0] * inv;
            d[1] = s[1] + d[1] * inv;
            d[2] = s[2] + d[2] * inv;
            d[3] = s[3] + d[3] * inv;
        }
    }

    /* premultiplied BGRA output (canvas alpha is 1, so premultiplied == straight) */
    for (size_t i = 0; i < npix; i++) {
        float r = std::clamp(canvas[i * 4 + 0], 0.0f, 1.0f);
        float g = std::clamp(canvas[i * 4 + 1], 0.0f, 1.0f);
        float b = std::clamp(canvas[i * 4 + 2], 0.0f, 1.0f);
        uint8_t *o = out + i * 4;
        o[0] = (uint8_t)std::min(255L, std::lround((double)b * 255.0));
        o[1] = (uint8_t)std::min(255L, std::lround((double)g * 255.0));
        o[2] = (uint8_t)std::min(255L, std::lround((double)r * 255.0));
        o[3] = 255;
    }
    return 0;
}

static void fb_dump_ppm(const uint8_t *bgra, int w, int h) {
    const char *path = std::getenv("FRAME_BLOOD_SCENE_DUMP");
    if (!path || !*path) return;
    FILE *f = std::fopen(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<uint8_t> row((size_t)w * 3);
    for (int y = 0; y < h; y++) {
        const uint8_t *s = bgra + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            row[x * 3 + 0] = s[x * 4 + 2];
            row[x * 3 + 1] = s[x * 4 + 1];
            row[x * 3 + 2] = s[x * 4 + 0];
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
}

/* ---------------- M3.2m audio reactivity: PCM analysis + WASAPI loopback ---------------- */

constexpr int kAudioN = 1024;
constexpr double kAudioBandDecay = 0.8;

/* In-place iterative radix-2 FFT (kAudioN real inputs in re[], im[] zeroed). */
static void fb_audio_fft(double *re, double *im) {
    const int n = kAudioN;
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * 3.14159265358979323846 / (double)len;
        const double wr = std::cos(ang), wi = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            double cr = 1.0, ci = 0.0;
            for (int k = 0; k < len / 2; k++) {
                const int a = i + k, b = a + len / 2;
                const double xr = re[b] * cr - im[b] * ci;
                const double xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
                const double nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

/* One Hann-windowed 1024-sample window -> bass (20-200 Hz), mid (200-2k), treble (2k-12k),
 * level (2*RMS); rise immediately, decay by kAudioBandDecay per window. */
static void fb_audio_analyze_window(FbScene &sc, const float *w, int rate) {
    double re[kAudioN], im[kAudioN];
    double sumsq = 0.0;
    for (int i = 0; i < kAudioN; i++) {
        const double win = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (double)i / (double)(kAudioN - 1));
        re[i] = (double)w[i] * win;
        im[i] = 0.0;
        sumsq += (double)w[i] * (double)w[i];
    }
    const double rms = std::sqrt(sumsq / (double)kAudioN);
    fb_audio_fft(re, im);
    double band[3] = {0.0, 0.0, 0.0};
    if (rate > 0) {
        for (int k = 1; k < kAudioN / 2; k++) {
            const double f = (double)k * (double)rate / (double)kAudioN;
            const double amp = 4.0 * std::hypot(re[k], im[k]) / (double)kAudioN;
            const int bi = (f >= 20.0 && f < 200.0) ? 0 : (f >= 200.0 && f < 2000.0) ? 1 : (f >= 2000.0 && f < 12000.0) ? 2 : -1;
            if (bi >= 0) band[bi] += amp * amp;
        }
    }
    double raw[4];
    for (int i = 0; i < 3; i++) raw[i] = std::sqrt(band[i]);
    raw[3] = rms * 2.0;
    std::lock_guard<std::mutex> lk(sc.audio_mutex);
    for (int i = 0; i < 4; i++) {
        raw[i] = std::clamp(raw[i], 0.0, 1.0);
        sc.audio_cur[i] = raw[i] > sc.audio_cur[i] ? raw[i] : sc.audio_cur[i] * kAudioBandDecay;
        if (sc.audio_cur[i] < 0.0005) sc.audio_cur[i] = 0.0;
        sc.audio_bands[i].store((float)sc.audio_cur[i], std::memory_order_relaxed);
    }
}

/* Appends mono samples and analyzes every complete 1024-sample window. */
static void fb_audio_ingest(FbScene &sc, const float *mono, size_t n, int rate) {
    if (!mono || n == 0) return;
    {
        std::lock_guard<std::mutex> lk(sc.audio_mutex);
        sc.audio_pending.insert(sc.audio_pending.end(), mono, mono + n);
    }
    std::vector<float> win;
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(sc.audio_mutex);
            if (sc.audio_pending.size() < (size_t)kAudioN) break;
            win.assign(sc.audio_pending.begin(), sc.audio_pending.begin() + kAudioN);
            sc.audio_pending.erase(sc.audio_pending.begin(), sc.audio_pending.begin() + kAudioN);
        }
        fb_audio_analyze_window(sc, win.data(), rate);
    }
}

/* Loopback capture thread: default render endpoint, shared mode, mix format (float32/PCM16). */
static void fb_audio_loop(FbScene *sc) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = nullptr;
    IMMDevice *dev = nullptr;
    IAudioClient *client = nullptr;
    IAudioCaptureClient *cap = nullptr;
    WAVEFORMATEX *fmt = nullptr;
    bool started = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), (void **)&en)) && en &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client)) && client &&
        SUCCEEDED(client->GetMixFormat(&fmt)) && fmt &&
        SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 1000000, 0, fmt,
                                     nullptr)) &&
        SUCCEEDED(client->GetService(__uuidof(IAudioCaptureClient), (void **)&cap)) && cap &&
        SUCCEEDED(client->Start()))
        started = true;
    const int rate = (started && fmt) ? (int)fmt->nSamplesPerSec : 48000;
    const int ch = (started && fmt && fmt->nChannels > 0) ? (int)fmt->nChannels : 2;
    const bool is_float =
        started && fmt && (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                           (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->wBitsPerSample == 32));
    const bool is_pcm16 = started && fmt && fmt->wFormatTag == WAVE_FORMAT_PCM && fmt->wBitsPerSample == 16;
    std::vector<float> mono;
    while (started && !sc->audio_cap->stop.load(std::memory_order_relaxed)) {
        Sleep(10);
        UINT32 pkt = 0;
        while (SUCCEEDED(cap->GetNextPacketSize(&pkt)) && pkt > 0) {
            BYTE *data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            if (frames > 0) {
                mono.assign((size_t)frames, 0.0f);
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                    if (is_float) {
                        const float *p = (const float *)data;
                        for (UINT32 f = 0; f < frames; f++) {
                            float s = 0.0f;
                            for (int c = 0; c < ch; c++) s += p[(size_t)f * (size_t)ch + (size_t)c];
                            mono[(size_t)f] = s / (float)ch;
                        }
                    } else if (is_pcm16) {
                        const int16_t *p = (const int16_t *)data;
                        for (UINT32 f = 0; f < frames; f++) {
                            float s = 0.0f;
                            for (int c = 0; c < ch; c++) s += p[(size_t)f * (size_t)ch + (size_t)c] / 32768.0f;
                            mono[(size_t)f] = s / (float)ch;
                        }
                    }
                }
                if (is_float || is_pcm16) fb_audio_ingest(*sc, mono.data(), mono.size(), rate);
            }
            cap->ReleaseBuffer(frames);
        }
    }
    if (client) client->Stop();
    if (cap) cap->Release();
    if (client) client->Release();
    if (fmt) CoTaskMemFree(fmt);
    if (dev) dev->Release();
    if (en) en->Release();
    CoUninitialize();
}

static int32_t fb_audio_start(FbScene *sc) {
    if (!sc) return -1;
    if (sc->audio_cap) return 0;
    FbAudioCapture *cap = nullptr;
    try {
        cap = new FbAudioCapture();
        cap->thread = std::thread(fb_audio_loop, sc);
    } catch (...) {
        delete cap;
        return -2;
    }
    sc->audio_cap = cap;
    return 0;
}

static void fb_audio_stop(FbScene *sc) {
    if (!sc || !sc->audio_cap) return;
    sc->audio_cap->stop.store(true, std::memory_order_relaxed);
    if (sc->audio_cap->thread.joinable()) sc->audio_cap->thread.join();
    delete sc->audio_cap;
    sc->audio_cap = nullptr;
}

} // namespace

extern "C" int32_t fb_win_scene_audio_feed(FbScene *scene, const float *interleaved, int32_t frames, int32_t channels,
                                           int32_t sample_rate) {
    if (!scene || !interleaved || frames < 0 || channels <= 0 || channels > 8 || sample_rate < 1000) return -1;
    if (frames == 0) return 0;
    try {
        std::vector<float> mono((size_t)frames);
        for (int32_t f = 0; f < frames; f++) {
            float s = 0.0f;
            for (int32_t c = 0; c < channels; c++) s += interleaved[(size_t)f * (size_t)channels + (size_t)c];
            mono[(size_t)f] = s / (float)channels;
        }
        fb_audio_ingest(*scene, mono.data(), mono.size(), (int)sample_rate);
    } catch (...) {
        return -5;
    }
    return 0;
}

extern "C" int32_t fb_win_scene_audio_get(const FbScene *scene, double *out4) {
    if (!scene || !out4) return -1;
    for (int i = 0; i < 4; i++) out4[i] = (double)scene->audio_bands[i].load(std::memory_order_relaxed);
    return 0;
}

extern "C" int32_t fb_win_scene_audio_start(FbScene *scene) { return fb_audio_start(scene); }
extern "C" void fb_win_scene_audio_stop(FbScene *scene) { fb_audio_stop(scene); }

extern "C" int32_t fb_win_scene_open(const uint8_t *project_dir, size_t dir_len, FbScene **out_scene,
                                     char *diag, size_t diag_len) {
    if (out_scene) *out_scene = nullptr;
    Diag d;
    auto finish = [&](int32_t rc) {
        fb_finish_diag(d, diag, diag_len);
        return rc;
    };
    if (!out_scene) return finish(-1);
    if (!project_dir || dir_len == 0 || dir_len > 32768) return finish(-1);
    if (memchr(project_dir, '\0', dir_len) != nullptr) return finish(-1);
    std::string dir(reinterpret_cast<const char *>(project_dir), dir_len);
    int32_t rc = -5;
    try {
        std::unique_ptr<FbScene> sc(new FbScene());
        rc = fb_open_scene(dir, *sc, d);
        if (rc == 0) *out_scene = sc.release();
    } catch (const std::bad_alloc &) {
        d.add("out of memory");
        rc = -5;
    } catch (...) {
        d.add("internal error while opening scene");
        rc = -5;
    }
    return finish(rc);
}

extern "C" void fb_win_scene_close(FbScene *scene) {
    if (!scene) return;
    fb_audio_stop(scene);
    fb_win_scene_gpu_release(scene);
    /* M3.4d: close any MP4 video texture decoders held by image layers. */
    for (Layer &L : scene->layers) {
        if (L.tex && L.tex->is_video && L.tex->video) {
            fb_video_close(L.tex->video);
            L.tex->video = nullptr;
        }
    }
    delete scene;
}

extern "C" void fb_win_scene_set_time(FbScene *scene, double time_secs) {
    if (!scene) return;
    scene->anim_time = (std::isfinite(time_secs) && time_secs > 0.0) ? time_secs : 0.0;
}

extern "C" double fb_win_scene_get_time(const FbScene *scene) {
    return scene ? scene->anim_time : 0.0;
}

extern "C" int32_t fb_win_scene_is_animated(const FbScene *scene) {
    return (scene && scene->dynamic) ? 1 : 0;
}

extern "C" void fb_win_scene_set_storage_dir(const char *dir) {
    g_fb_scene_storage_dir = dir ? dir : "";
}

extern "C" void fb_win_scene_set_input(FbScene *scene, double screen_x, double screen_y, int32_t left_down) {
    if (!scene) return;
    scene->input_screen_x = std::isfinite(screen_x) ? screen_x : 0.0;
    scene->input_screen_y = std::isfinite(screen_y) ? screen_y : 0.0;
    scene->input_left_down = left_down != 0;
}

extern "C" int32_t fb_win_scene_compose(FbScene *scene, double cursor_nx, double cursor_ny,
                                        uint8_t *out_bgra, int32_t out_w, int32_t out_h) {
    if (!scene || !out_bgra) return -1;
    int32_t rc = -5;
    try {
        rc = fb_compose_scene(*scene, cursor_nx, cursor_ny, out_bgra, out_w, out_h);
        if (rc == 0) fb_dump_ppm(out_bgra, out_w, out_h);
    } catch (const std::bad_alloc &) {
        rc = -5;
    } catch (...) {
        rc = -5;
    }
    return rc;
}

extern "C" int32_t fb_win_scene_render_bgra(const uint8_t *project_dir, size_t dir_len, uint8_t *out_bgra,
                                            int32_t out_w, int32_t out_h, char *diag, size_t diag_len) {
    if (!out_bgra || out_w <= 0 || out_h <= 0 ||
        (uint64_t)out_w * (uint64_t)out_h > 64ull * 1024 * 1024) {
        Diag d;
        fb_finish_diag(d, diag, diag_len);
        return -1;
    }
    FbScene *scene = nullptr;
    int32_t rc = fb_win_scene_open(project_dir, dir_len, &scene, diag, diag_len);
    if (rc != 0) return rc;
    rc = fb_win_scene_compose(scene, 0.0, 0.0, out_bgra, out_w, out_h);
    fb_win_scene_close(scene);
    return rc;
}

extern "C" int32_t fb_win_scene_selftest(void) {
    /* LZ4 literal-only block: "hello" */
    {
        const uint8_t src[] = {0x50, 'h', 'e', 'l', 'l', 'o'};
        uint8_t dst[8];
        size_t got = fb_lz4_decompress(src, sizeof(src), dst, sizeof(dst));
        if (got != 5 || memcmp(dst, "hello", 5) != 0) return -1;
    }
    /* LZ4 overlap match: literals "abc", offset 3, match 9 -> "abcabcabcabc" */
    {
        const uint8_t src[] = {0x35, 'a', 'b', 'c', 0x03, 0x00};
        uint8_t dst[12];
        size_t got = fb_lz4_decompress(src, sizeof(src), dst, sizeof(dst));
        if (got != 12 || memcmp(dst, "abcabcabcabc", 12) != 0) return -2;
    }
    /* LZ4 malformed offset must fail */
    {
        const uint8_t src[] = {0x10, 'a', 0x05, 0x00};
        uint8_t dst[16];
        if (fb_lz4_decompress(src, sizeof(src), dst, sizeof(dst)) != (size_t)-1) return -3;
    }
    /* BC1 4-color block: c0=red 0xF800, c1=blue 0x001F, indices 0,1,2,3 */
    {
        uint8_t blk[8] = {0x00, 0xF8, 0x1F, 0x00, 0xE4, 0xE4, 0xE4, 0xE4};
        uint8_t px[16][4];
        fb_decode_color_block(blk, px, true);
        if (px[0][0] != 255 || px[0][2] != 0 || px[0][3] != 255) return -4;
        if (px[1][2] != 255 || px[1][0] != 0) return -5;
        if (px[2][0] != 170 || px[2][2] != 85) return -6;
        if (px[3][0] != 85 || px[3][2] != 170) return -7;
    }
    /* JSON parse */
    {
        const char *doc = "{\"a\":[1,2,{\"b\":\"x\\u0041\"}],\"c\":true}";
        Json j;
        std::string err;
        if (!fb_parse_json((const uint8_t *)doc, strlen(doc), j, err)) return -8;
        const Json *a = j.get("a");
        if (!a || a->type != Json::Arr || a->a.size() != 3) return -9;
        if (a->a[2].get("b")->s != "xA") return -10;
        const Json *c = j.get("c");
        if (!c || c->type != Json::Bool || !c->b) return -11;
        const char *bad = "{\"a\":";
        Json j2;
        if (fb_parse_json((const uint8_t *)bad, strlen(bad), j2, err)) return -12;
    }
    /* path normalization */
    {
        std::string n;
        if (!fb_normalize_rel("models\\a.json", n) || n != "models/a.json") return -13;
        if (fb_normalize_rel("../a", n) || fb_normalize_rel("/abs", n) || fb_normalize_rel("C:/x", n) ||
            fb_normalize_rel("a/../../b", n))
            return -14;
        if (!fb_normalize_rel("./a//b.tex", n) || n != "a/b.tex") return -15;
    }
    /* tiny TEX containers: BC3 (v1), BC2, R8, RG88 and TEXB0004 (raw, is_video_mp4=0) */
    {
        auto put = [](std::vector<uint8_t> &v, uint32_t x) {
            for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
        };
        auto mk_tex = [&](uint32_t format, uint32_t w, uint32_t h, int ver, const std::vector<uint8_t> &payload) {
            std::vector<uint8_t> v;
            auto magic = [&](const char *m8) {
                for (int i = 0; i < 8; i++) v.push_back((uint8_t)m8[i]);
                v.push_back(0);
            };
            magic("TEXV0005");
            magic("TEXI0001");
            put(v, format);
            put(v, 0);
            put(v, w);
            put(v, h);
            put(v, w);
            put(v, h);
            put(v, 0);
            std::string tm = std::string("TEXB000") + (char)('0' + ver);
            magic(tm.c_str());
            put(v, 1);
            if (ver >= 3) put(v, 0xFFFFFFFFu);
            if (ver >= 4) put(v, 0);
            put(v, 1);
            put(v, w);
            put(v, h);
            if (ver >= 2) {
                put(v, 0);
                put(v, (uint32_t)payload.size());
            }
            put(v, (uint32_t)payload.size());
            v.insert(v.end(), payload.begin(), payload.end());
            return v;
        };
        Texture t;
        std::string e;
        /* BC3: a0=200, a1=100, indices 0 -> alpha 200; color red */
        std::vector<uint8_t> bc3(16, 0);
        bc3[0] = 200;
        bc3[1] = 100;
        bc3[8] = 0x00;
        bc3[9] = 0xF8;
        bc3[10] = 0x00;
        bc3[11] = 0xF8;
        std::vector<uint8_t> tex = mk_tex(4, 4, 4, 1, bc3);
        if (!fb_decode_tex(tex.data(), tex.size(), t, e)) return -16;
        if (t.w != 4 || t.h != 4 || t.rgba[0] != 255 || t.rgba[1] != 0 || t.rgba[3] != 200) return -17;
        /* BC2: alpha nibbles 15,8 -> 255,136; color white */
        std::vector<uint8_t> bc2(16, 0);
        bc2[0] = 0x8F;
        for (int i = 8; i < 16; i++) bc2[i] = 0xFF;
        tex = mk_tex(6, 4, 4, 1, bc2);
        if (!fb_decode_tex(tex.data(), tex.size(), t, e)) return -18;
        if (t.rgba[3] != 255 || t.rgba[4 + 3] != 136 || t.rgba[4] != 255) return -19;
        /* R8 and RG88 */
        tex = mk_tex(9, 2, 1, 1, std::vector<uint8_t>{10, 200});
        if (!fb_decode_tex(tex.data(), tex.size(), t, e)) return -20;
        if (t.rgba[0] != 10 || t.rgba[4] != 200 || t.rgba[7] != 255) return -21;
        tex = mk_tex(8, 1, 1, 1, std::vector<uint8_t>{10, 20});
        if (!fb_decode_tex(tex.data(), tex.size(), t, e)) return -22;
        if (t.rgba[0] != 10 || t.rgba[1] != 20 || t.rgba[2] != 0 || t.rgba[3] != 255) return -23;
        /* TEXB0004 raw with is_video_mp4=0 (RGBA8888 1x1) */
        tex = mk_tex(0, 1, 1, 4, std::vector<uint8_t>{1, 2, 3, 4});
        if (!fb_decode_tex(tex.data(), tex.size(), t, e)) return -24;
        if (t.rgba[0] != 1 || t.rgba[3] != 4) return -25;
        /* unsupported format must be reported, not guessed */
        tex = mk_tex(99, 1, 1, 1, std::vector<uint8_t>{0, 0, 0, 0});
        if (fb_decode_tex(tex.data(), tex.size(), t, e)) return -26;
    }
    /* parallax formula: depth * 100 units * cameraScale * cursor, screen-down cursor maps
     * to -Y in scene units, zero depth never moves, large offsets clamp at +/-200 */
    {
        FbScene sc;
        Layer L;
        double ox = 0, oy = 0;
        L.parallax_x = 0.2;
        L.parallax_y = 0.1;
        fb_parallax_offset(sc, L, 0.5, 0.5, ox, oy);
        if (std::fabs(ox - 10.0) > 1e-9 || std::fabs(oy + 5.0) > 1e-9) return -27;
        fb_parallax_offset(sc, L, 0.0, 0.0, ox, oy);
        if (ox != 0.0 || oy != 0.0) return -28;
        Layer Z;
        fb_parallax_offset(sc, Z, 0.5, -0.5, ox, oy);
        if (ox != 0.0 || oy != 0.0) return -29;
        L.parallax_x = 10.0;
        L.parallax_y = -10.0;
        fb_parallax_offset(sc, L, 0.5, 0.5, ox, oy);
        if (ox != 200.0 || oy != 200.0) return -30;
        sc.cam_amount = 0.0;
        fb_parallax_offset(sc, L, 0.5, 0.5, ox, oy);
        if (ox != 0.0 || oy != 0.0) return -31;
    }
    /* M3.1b: timeline parsing, slopes, sampling modes, relative, channels. */
    {
        auto parse_anim = [](const char *doc, Timeline &tl, Diag &dg) -> bool {
            Json j;
            std::string err;
            if (!fb_parse_json((const uint8_t *)doc, strlen(doc), j, err)) return false;
            return fb_parse_timeline(&j, "t", "origin", tl, dg);
        };
        auto close_to = [](double a, double b) { return std::fabs(a - b) < 1e-6; };
        Diag dg;
        /* Automatically-handled wrapping loop: slopes wrap through the loop boundary. */
        Timeline loop_tl;
        const char *loop_doc =
            "{\"c0\":["
            "{\"frame\":0,\"value\":0,\"back\":{\"enabled\":true,\"magic\":true},\"front\":{\"enabled\":true,\"magic\":true}},"
            "{\"frame\":10,\"value\":10,\"back\":{\"enabled\":true,\"magic\":true},\"front\":{\"enabled\":true,\"magic\":true}},"
            "{\"frame\":20,\"value\":10,\"back\":{\"enabled\":true,\"magic\":true},\"front\":{\"enabled\":true,\"magic\":true}},"
            "{\"frame\":30,\"value\":0,\"back\":{\"enabled\":true,\"magic\":true},\"front\":{\"enabled\":true,\"magic\":true}},"
            "{\"frame\":40,\"value\":0,\"back\":{\"enabled\":true,\"magic\":true},\"front\":{\"enabled\":true,\"magic\":true}}],"
            "\"options\":{\"fps\":10,\"length\":40,\"mode\":\"loop\",\"wraploop\":true}}";
        if (!parse_anim(loop_doc, loop_tl, dg) || loop_tl.ch[0].size() != 5) return -32;
        if (!close_to(loop_tl.ch[0][0].slope_in, 0.5) || !close_to(loop_tl.ch[0][0].slope_out, 0.5) ||
            !close_to(loop_tl.ch[0][4].slope_in, 0.5) || !close_to(loop_tl.ch[0][4].slope_out, 0.5))
            return -33;

        /* Linear (disabled handles) single: frame 2.5 at t=0.25, clamps at t=2.0. */
        Timeline lin;
        const char *lin_doc =
            "{\"c0\":[{\"frame\":0,\"value\":0,\"front\":{\"enabled\":false}},"
            "{\"frame\":10,\"value\":10,\"back\":{\"enabled\":false}}],"
            "\"options\":{\"fps\":10,\"length\":10,\"mode\":\"single\"}}";
        if (!parse_anim(lin_doc, lin, dg)) return -34;
        double base1[1] = {0.0}, out1[1];
        if (!fb_tl_eval(lin, base1, out1, 1, 0.25) || !close_to(out1[0], 2.5)) return -35;
        fb_tl_eval(lin, base1, out1, 1, 2.0);
        if (!close_to(out1[0], 10.0)) return -36;

        /* Mirror bounces back; loop wraps. */
        Timeline mir = lin, lp = lin;
        mir.mode = Timeline::Mirror;
        fb_tl_eval(mir, base1, out1, 1, 1.5);
        if (!close_to(out1[0], 5.0)) return -37;
        lp.mode = Timeline::Loop;
        fb_tl_eval(lp, base1, out1, 1, 0.25);
        if (!close_to(out1[0], 2.5)) return -38;
        fb_tl_eval(lp, base1, out1, 1, 1.25);
        if (!close_to(out1[0], 2.5)) return -39;
        fb_tl_eval(lp, base1, out1, 1, 1.0);
        if (!close_to(out1[0], 0.0)) return -40;

        /* Relative adds to the base; channels without keys keep base values. */
        Timeline rel = lin, chans = lin;
        rel.relative = true;
        double base3[3] = {10.0, 2.0, 3.0}, out3[3];
        fb_tl_eval(rel, base3, out3, 1, 0.5);
        if (!close_to(out3[0], 15.0)) return -41;
        fb_tl_eval(chans, base3, out3, 3, 0.5);
        if (!close_to(out3[0], 5.0) || !close_to(out3[1], 2.0) || !close_to(out3[2], 3.0)) return -42;

        /* Unplayable animations are refused, not guessed. */
        Timeline bad;
        if (parse_anim("{\"c0\":[{\"frame\":0,\"value\":0}],\"options\":{\"fps\":0,\"length\":10}}", bad, dg))
            return -43;
        if (parse_anim("{\"c0\":[{\"frame\":0,\"value\":0}],\"options\":{\"fps\":30,\"length\":10,\"mode\":\"bounce\"}}",
                       bad, dg))
            return -44;
        if (parse_anim("{\"c0\":[],\"options\":{\"fps\":30,\"length\":10}}", bad, dg)) return -45;
        /* Default flat handles ease (smoothstep): frame 2.5 -> 1.5625, not 2.5. */
        Timeline eased;
        if (!parse_anim("{\"c0\":[{\"frame\":0,\"value\":0},{\"frame\":10,\"value\":10}],"
                        "\"options\":{\"fps\":10,\"length\":10,\"mode\":\"single\"}}",
                        eased, dg))
            return -46;
        fb_tl_eval(eased, base1, out1, 1, 0.25);
        if (!close_to(out1[0], 1.5625)) return -47;
    }
    /* M3.1b: TEXS frames, multi-image TEXB, sprite frame timing. */
    {
        auto put = [](std::vector<uint8_t> &v, uint32_t x) {
            for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
        };
        auto putf = [](std::vector<uint8_t> &v, float f) {
            uint32_t x = 0;
            memcpy(&x, &f, 4);
            for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
        };
        auto magic = [](std::vector<uint8_t> &v, const char *m8) {
            for (int i = 0; i < 8; i++) v.push_back((uint8_t)m8[i]);
            v.push_back(0);
        };
        std::vector<uint8_t> v;
        magic(v, "TEXV0005");
        magic(v, "TEXI0001");
        put(v, 0);      /* RGBA8888 */
        put(v, 4);      /* IS_GIF */
        put(v, 4); put(v, 2); put(v, 4); put(v, 2); put(v, 0);
        magic(v, "TEXB0002");
        put(v, 2); /* image_count */
        for (int img = 0; img < 2; img++) {
            put(v, 1); /* mip_count */
            put(v, 4); put(v, 2);
            put(v, 0); put(v, 0); /* not lz4, decompressed size unused */
            put(v, 32);
            for (int px = 0; px < 8; px++) {
                if (img == 0) v.insert(v.end(), {255, 0, 0, 255});
                else v.insert(v.end(), {0, 0, 255, 255});
            }
        }
        magic(v, "TEXS0002");
        put(v, 2); /* frame_count */
        /* frame 0: image 0, 0.25s, corner (0,0), across (2,0), down (0,2) */
        put(v, 0); putf(v, 0.25f);
        putf(v, 0.0f); putf(v, 0.0f); putf(v, 2.0f); putf(v, 0.0f); putf(v, 0.0f); putf(v, 2.0f);
        /* frame 1: image 1, 0.5s, corner (2,2), across (0,-2), down (2,0) (turned frame) */
        put(v, 1); putf(v, 0.5f);
        putf(v, 2.0f); putf(v, 2.0f); putf(v, 0.0f); putf(v, -2.0f); putf(v, 2.0f); putf(v, 0.0f);
        Texture t;
        std::string e;
        if (!fb_decode_tex(v.data(), v.size(), t, e)) return -48;
        if (t.w != 4 || t.h != 2 || t.extra.size() != 1 || t.frames.size() != 2) return -49;
        if (t.image_count() != 2 || t.image_rgba(1)[0] != 0 || t.image_rgba(1)[2] != 255) return -50;
        const TexFrame &f0 = t.frames[0], &f1 = t.frames[1];
        if (f0.image != 0 || std::fabs(f0.seconds - 0.25) > 1e-9 || f0.u0 != 0.0 || f0.v0 != 0.0 ||
            std::fabs(f0.ax - 0.5) > 1e-9 || f0.ay != 0.0 || f0.bx != 0.0 || std::fabs(f0.by - 1.0) > 1e-9)
            return -51;
        if (f1.image != 1 || std::fabs(f1.seconds - 0.5) > 1e-9 || std::fabs(f1.u0 - 0.5) > 1e-9 ||
            std::fabs(f1.v0 - 1.0) > 1e-9 || f1.ax != 0.0 || std::fabs(f1.ay + 1.0) > 1e-9 ||
            std::fabs(f1.bx - 0.5) > 1e-9 || f1.by != 0.0)
            return -52;

        Texture sp;
        const double secs[3] = {0.1, 0.3, 0.1};
        for (int i = 0; i < 3; i++) {
            TexFrame fr;
            fr.image = 0;
            fr.seconds = secs[i];
            fr.u0 = 0.25 * i;
            sp.frames.push_back(fr);
        }
        const double times[9] = {0.0, 0.05, 0.1, 0.39, 0.4, 0.45, 0.5, 0.55, -0.05};
        const int expect[9] = {0, 0, 1, 1, 2, 2, 0, 0, 2};
        for (int i = 0; i < 9; i++) {
            if (fb_sprite_frame_at(sp, times[i]) != expect[i]) return -53;
        }
        /* Zero-duration first frame is skipped when it has no time to show. */
        Texture z;
        TexFrame z0, z1;
        z0.seconds = 0.0;
        z1.seconds = 0.1;
        z.frames = {z0, z1};
        /* End. Then fixture-level deterministic playback checks when run from the repo root. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-scene";
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, nullptr, 0) == 0 && fx) {
                const int W = 64, H = 36;
                std::vector<uint8_t> a((size_t)W * H * 4), b((size_t)W * H * 4), c((size_t)W * H * 4);
                auto at = [&](const std::vector<uint8_t> &img, int x, int y, int ch) {
                    return (int)img[((size_t)y * W + x) * 4 + ch];
                };
                if (!fb_win_scene_is_animated(fx)) { fb_win_scene_close(fx); return -55; }
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, a.data(), W, H) != 0) { fb_win_scene_close(fx); return -56; }
                fb_win_scene_set_time(fx, 0.6);
                if (fb_win_scene_compose(fx, 0.0, 0.0, b.data(), W, H) != 0) { fb_win_scene_close(fx); return -56; }
                fb_win_scene_set_time(fx, 1.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, c.data(), W, H) != 0) { fb_win_scene_close(fx); return -56; }
                /* mover (orange, linear origin c0 6->22 @ 10fps/10 frames): x=6 at t=0, x=15.6 at t=0.6 */
                if (at(a, 6, 6, 2) < 230 || at(a, 6, 6, 1) < 80 || at(a, 6, 6, 1) > 130 || at(a, 6, 6, 0) > 80) {
                    fb_win_scene_close(fx);
                    return -57;
                }
                if (at(a, 15, 6, 0) > 90 || at(a, 15, 6, 2) > 40) { fb_win_scene_close(fx); return -58; }
                if (at(b, 15, 6, 2) < 230 || at(b, 15, 6, 1) < 80 || at(b, 15, 6, 1) > 130) {
                    fb_win_scene_close(fx);
                    return -58;
                }
                /* TEXS sprite sheet: red image 0 for 0.5s, green image 1 from 0.5s to 1.0s */
                if (at(a, 44, 5, 2) < 180 || at(a, 44, 5, 1) > 80 || at(b, 44, 5, 2) > 90 ||
                    at(b, 44, 5, 1) < 150) {
                    fb_win_scene_close(fx);
                    return -59;
                }
                /* alpha timeline on blue square: 1.0 at t=0, 0.55 at t=0.6, 0.25 at t=1.0 */
                if (at(a, 29, 7, 0) < 249 || at(a, 29, 7, 1) < 147 || at(a, 29, 7, 1) > 159 ||
                    at(a, 29, 7, 2) < 45 || at(a, 29, 7, 2) > 57) {
                    fb_win_scene_close(fx);
                    return -60;
                }
                if (at(b, 29, 7, 0) < 170 || at(b, 29, 7, 0) > 181 || at(b, 29, 7, 1) < 102 ||
                    at(b, 29, 7, 1) > 113 || at(b, 29, 7, 2) < 35 || at(b, 29, 7, 2) > 46) {
                    fb_win_scene_close(fx);
                    return -60;
                }
                /* loop length 1.0s: t=1.0 returns to the t=0 picture (within 1 LSB), except the
                 * fx-gpu scroll layer which moves continuously (x 22..30, y 26..34 pixels) */
                for (size_t i = 0; i < a.size(); i += 4) {
                    size_t px = (i / 4) % (size_t)W, py = (i / 4) / (size_t)W;
                    if (px >= 22 && px < 30 && py >= 26 && py < 34) continue; /* fx-gpu scroll */
                    if (px >= 22 && px < 42 && py >= 8 && py < 28) continue;  /* dust particle system */
                    if (px >= 28 && px < 44 && py < 12) continue;            /* sparks spritetrail particles */
                    if (px < 15 && py >= 14 && py < 34) continue;             /* swirl turbulence/attract */
                    if (px >= 44 && px < 62 && py >= 10 && py < 22) continue; /* comet ropetrail */
                    if (px >= 44 && px < 64 && py >= 20 && py < 30) continue; /* animated puppet + tip */
                    for (int ch = 0; ch < 4; ch++) {
                        if (std::abs((int)a[i + ch] - (int)c[i + ch]) > 1) {
                            fb_win_scene_close(fx);
                            return -61;
                        }
                    }
                }
                /* particles (dust, translucent yellow sprites around scene 32,18): drawn and moving */
                {
                    int dust_px = 0, dust_diff = 0;
                    for (int py = 8; py < 28; py++) {
                        for (int px = 22; px < 42; px++) {
                            size_t idx = ((size_t)py * W + px) * 4;
                            if (std::abs((int)b[idx + 0] - 77) > 3 || std::abs((int)b[idx + 1] - 51) > 3 ||
                                std::abs((int)b[idx + 2] - 26) > 3)
                                dust_px++;
                            if (std::abs((int)b[idx] - (int)a[idx]) + std::abs((int)b[idx + 1] - (int)a[idx + 1]) +
                                    std::abs((int)b[idx + 2] - (int)a[idx + 2]) >
                                9)
                                dust_diff++;
                        }
                    }
                    if (dust_px < 15) {
                        fb_win_scene_close(fx);
                        return -72;
                    }
                    if (dust_diff < 10) {
                        fb_win_scene_close(fx);
                        return -73;
                    }
                    /* sparks (additive cyan, sphererandom around 36,33): present at t=0.6 */
                    int sparks_px = 0;
                    for (int py = 0; py < 8; py++) {
                        for (int px = 29; px < 44; px++) {
                            size_t idx = ((size_t)py * W + px) * 4;
                            if ((int)b[idx + 0] > 97 && (int)b[idx + 1] > 71) sparks_px++;
                        }
                    }
                    if (sparks_px < 3) {
                        fb_win_scene_close(fx);
                        return -74;
                    }
                    /* swirl (turbulentvelocityrandom + turbulence + controlpointattract around 6,12) */
                    int swirl_px = 0, swirl_diff = 0;
                    for (int py = 16; py < 29; py++) {
                        for (int px = 0; px < 15; px++) {
                            size_t idx = ((size_t)py * W + px) * 4;
                            if (std::abs((int)b[idx + 0] - 77) > 3 || std::abs((int)b[idx + 1] - 51) > 3 ||
                                std::abs((int)b[idx + 2] - 26) > 3)
                                swirl_px++;
                            if (std::abs((int)b[idx] - (int)a[idx]) + std::abs((int)b[idx + 1] - (int)a[idx + 1]) +
                                    std::abs((int)b[idx + 2] - (int)a[idx + 2]) >
                                9)
                                swirl_diff++;
                        }
                    }
                    if (swirl_px < 6) {
                        fb_win_scene_close(fx);
                        return -82;
                    }
                    if (swirl_diff < 6) {
                        fb_win_scene_close(fx);
                        return -83;
                    }
                    /* comet (ropetrail ribbon particles moving left from 58,20) */
                    int comet_px = 0, comet_diff = 0;
                    for (int py = 10; py < 22; py++) {
                        for (int px = 44; px < 62; px++) {
                            size_t idx = ((size_t)py * W + px) * 4;
                            if ((int)b[idx + 2] > 180 && (int)b[idx + 1] > 160) comet_px++;
                            if (std::abs((int)b[idx] - (int)a[idx]) + std::abs((int)b[idx + 1] - (int)a[idx + 1]) +
                                    std::abs((int)b[idx + 2] - (int)a[idx + 2]) >
                                9)
                                comet_diff++;
                        }
                    }
                    if (comet_px < 3) {
                        fb_win_scene_close(fx);
                        return -95;
                    }
                    if (comet_diff < 4) {
                        fb_win_scene_close(fx);
                        return -96;
                    }
                }
                fb_win_scene_set_time(fx, -3.0);
                if (fb_win_scene_get_time(fx) != 0.0) { fb_win_scene_close(fx); return -62; }
                fb_win_scene_close(fx);
            }
        }
        /* M3.1c effects fixture: tint+opacity, brightness, scroll (time), blur (CPU), diag. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-fx";
            char diag[2048];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                const int W = 64, H = 36;
                std::vector<uint8_t> a((size_t)W * H * 4), b((size_t)W * H * 4);
                auto at = [&](const std::vector<uint8_t> &img, int x, int y, int ch) {
                    return (int)img[((size_t)y * W + x) * 4 + ch];
                };
                if (strstr(diag, "1 unsupported effect(s) skipped (first: waves)") == nullptr ||
                    strstr(diag, "invert") != nullptr) {
                    fb_win_scene_close(fx);
                    return -63;
                }
                if (!fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -64;
                }
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, a.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -65;
                }
                fb_win_scene_set_time(fx, 0.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, b.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -65;
                }
                /* tint (0.2 1 0.4), opacity 0.5 over clear (0.1 0.2 0.3) -> (38,153,89) */
                if (std::abs(at(a, 8, 8, 2) - 38) > 3 || std::abs(at(a, 8, 8, 1) - 153) > 3 ||
                    std::abs(at(a, 8, 8, 0) - 89) > 3) {
                    fb_win_scene_close(fx);
                    return -66;
                }
                if (std::abs(at(a, 8, 8, 2) - at(b, 8, 8, 2)) > 1) {
                    fb_win_scene_close(fx);
                    return -66;
                }
                /* brightness 0.5 on 0.5 grey -> 0.25 -> 64 at t=0; timeline linear to 1.0 at 10fps
                 * over 10 frames: at t=0.5 brightness 0.75 -> 0.375 -> 96 */
                if (std::abs(at(a, 8, 26, 2) - 64) > 2 || std::abs(at(a, 8, 26, 1) - 64) > 2) {
                    fb_win_scene_close(fx);
                    return -67;
                }
                if (std::abs(at(b, 8, 26, 2) - 96) > 3 || std::abs(at(b, 8, 26, 1) - 96) > 3) {
                    fb_win_scene_close(fx);
                    return -67;
                }
                /* scroll speed 1, repeat 1: (21,6) red->blue at t=0.5; (33,6) blue->red */
                if (at(a, 21, 6, 2) < 200 || at(a, 21, 6, 0) > 60) {
                    fb_win_scene_close(fx);
                    return -68;
                }
                if (at(b, 21, 6, 2) > 60 || at(b, 21, 6, 0) < 200) {
                    fb_win_scene_close(fx);
                    return -68;
                }
                if (at(a, 33, 6, 2) > 60 || at(b, 33, 6, 2) < 200) {
                    fb_win_scene_close(fx);
                    return -68;
                }
                /* blur (scale 0.5 -> radius 4 px): center (46,8) ~ (71,41,61), tail (41,8) ~ (48,46,69) */
                if (std::abs(at(a, 46, 8, 2) - 71) > 4 || std::abs(at(a, 46, 8, 1) - 41) > 4 ||
                    std::abs(at(a, 46, 8, 0) - 61) > 4) {
                    fb_win_scene_close(fx);
                    return -69;
                }
                if (std::abs(at(a, 41, 8, 2) - 48) > 4 || std::abs(at(a, 41, 8, 1) - 46) > 4 ||
                    std::abs(at(a, 41, 8, 0) - 69) > 4) {
                    fb_win_scene_close(fx);
                    return -70;
                }
                /* outside the blur halo stays clear */
                if (at(a, 36, 8, 2) > 32 || at(a, 36, 8, 0) > 83) {
                    fb_win_scene_close(fx);
                    return -71;
                }
                /* fx-script: brightness script 0.5 + 0.25*runtime on white -> 128 at t=0,
                 * 0.625 -> 159 at t=0.5 */
                if (std::abs(at(a, 30, 26, 2) - 128) > 2 || std::abs(at(a, 30, 26, 1) - 128) > 2 ||
                    std::abs(at(a, 30, 26, 0) - 128) > 2) {
                    fb_win_scene_close(fx);
                    return -98;
                }
                if (std::abs(at(b, 30, 26, 2) - 159) > 3 || std::abs(at(b, 30, 26, 1) - 159) > 3 ||
                    std::abs(at(b, 30, 26, 0) - 159) > 3) {
                    fb_win_scene_close(fx);
                    return -98;
                }
                fb_win_scene_close(fx);
            }
        }
        /* M3.2e oscillator operators: alpha/size swings, position displacement, blend envelope. */
        {
            ParticleSystem ps;
            ParticleAlive pt;
            pt.life = 1.0;
            pt.size = 1.0;
            pt.alpha = 1.0;
            pt.seed = 1234567;
            ParticleOp alpha;
            alpha.kind = ParticleOp::OscillateAlpha;
            alpha.frequency[0] = alpha.frequency[1] = 1.0;
            alpha.phase[0] = alpha.phase[1] = 0.0;
            alpha.osc_scale[0] = 0.5;
            alpha.osc_scale[1] = 1.0;
            alpha.blend[0] = alpha.blend[1] = 0.0;
            alpha.blend[2] = alpha.blend[3] = 1.0;
            ps.ops = {alpha};
            ParticleLook lk;
            pt.age = 0.0;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.alpha - 0.75) > 1e-9) return -78;
            pt.age = 0.25;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.alpha - 1.0) > 1e-9) return -78;
            pt.age = 0.75;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.alpha - 0.5) > 1e-9) return -78;
            ParticleOp place = alpha;
            place.kind = ParticleOp::OscillatePlace;
            place.osc_scale[0] = place.osc_scale[1] = 2.0;
            place.mask[0] = 1.0;
            place.mask[1] = 0.5;
            place.mask[2] = 0.0;
            ps.ops = {place};
            pt.age = 0.25;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.dx - 2.0) > 1e-9 || std::fabs(lk.dy - 1.0) > 1e-9) return -79;
            pt.age = 0.75;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.dx + 2.0) > 1e-9 || std::fabs(lk.dy + 1.0) > 1e-9) return -79;
            ParticleOp sz = alpha;
            sz.kind = ParticleOp::OscillateSize;
            sz.osc_scale[0] = sz.osc_scale[1] = 1.5;
            sz.blend[0] = 0.2;
            sz.blend[1] = 0.4;
            sz.blend[2] = 0.6;
            sz.blend[3] = 0.8;
            ps.ops = {sz};
            pt.age = 0.1;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.size - 1.0) > 1e-9) return -80;
            pt.age = 0.3;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.size - 1.25) > 1e-9) return -80;
            pt.age = 0.7;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.size - 1.25) > 1e-9) return -80;
            pt.age = 0.95;
            fb_p_look(ps, pt, lk);
            if (std::fabs(lk.size - 1.0) > 1e-9) return -80;
            /* M3.2g spritetrail: stretch along velocity clamped to [min,max]*size */
            ParticleSystem tr;
            tr.renderer_kind = 1;
            tr.trail_length = 0.2;
            tr.trail_min = 0.5;
            tr.trail_max = 2.0;
            pt.age = 0.5;
            pt.size = 1.0;
            pt.vx = 10.0;
            pt.vy = 0.0;
            fb_p_look(tr, pt, lk);
            if (std::fabs(lk.size - 1.0) > 1e-9 || std::fabs(lk.len - 2.0) > 1e-9 ||
                std::fabs(lk.rot + 1.5707963267948966) > 1e-9)
                return -88;
            pt.vx = 0.0;
            pt.vy = 4.0;
            pt.size = 2.0;
            fb_p_look(tr, pt, lk);
            if (std::fabs(lk.len - 1.0) > 1e-9 || std::fabs(lk.rot) > 1e-9) return -89;
            tr.renderer_kind = 0;
            fb_p_look(tr, pt, lk);
            if (std::fabs(lk.len - 2.0) > 1e-9) return -89;
            /* M3.2i ropetrail: history samples recorded each step after movement */
            ParticleSystem rp;
            rp.max = 4;
            rp.renderer_kind = 2;
            rp.trail_length = 0.5;
            ParticleEmitter rem;
            rem.shape = 0;
            rem.rate = 0.0;
            rem.burst = 0;
            rp.emitters.push_back(rem);
            ParticleOp mv;
            mv.kind = ParticleOp::Movement;
            mv.drag = 0.0;
            rp.ops.push_back(mv);
            fb_p_reset(rp);
            rp.burst_done = true;
            rp.parts[0].alive = true;
            rp.parts[0].px = 0.0;
            rp.parts[0].py = 0.0;
            rp.parts[0].vx = 10.0;
            rp.parts[0].vy = 0.0;
            rp.parts[0].life = 10.0;
            rp.parts[0].size = 1.0;
            rp.parts[0].alpha = 1.0;
            rp.parts[0].hist_count = 1;
            rp.parts[0].hist[0].x = 0.0;
            rp.parts[0].hist[0].y = 0.0;
            rp.parts[0].hist[0].t = 0.0;
            for (int hs = 0; hs < 3; hs++) fb_p_step(rp, 0.1);
            if (rp.parts[0].hist_count < 4 ||
                std::fabs(rp.parts[0].hist[rp.parts[0].hist_count - 1].x - 3.0) > 1e-9 ||
                std::fabs(rp.parts[0].hist[rp.parts[0].hist_count - 1].t - 0.3) > 1e-9)
                return -97;
        }
        /* M3.2f noise + turbulence/attract simulation mechanics. */
        {
            double prev = fb_noise3(7, 0.0, 0.25, 0.5);
            double maxabs = 0.0;
            for (int i = 1; i <= 400; i++) {
                double cur = fb_noise3(7, i * 0.01, 0.25, 0.5);
                if (!(std::fabs(cur) <= 1.0) || std::fabs(cur - prev) > 0.05) return -84;
                maxabs = std::max(maxabs, std::fabs(cur));
                prev = cur;
            }
            if (maxabs < 0.1) return -84;
            if (fb_noise3(7, 1.3, 0.25, 0.5) == fb_noise3(8, 1.3, 0.25, 0.5)) return -84;
            double fld[3] = {0, 0, 0};
            fb_noise_field(7, 1.3, 0.25, 0.5, fld);
            for (int c = 0; c < 3; c++)
                if (!(std::fabs(fld[c]) <= 1.0)) return -84;

            /* attract: particle at (5,0) pulled toward control 0 at origin, scale 10, dt 0.1 */
            ParticleSystem ps;
            ps.max = 4;
            fb_p_reset(ps);
            ps.burst_done = true;
            ParticleOp at;
            at.kind = ParticleOp::ControlPointAttract;
            at.control = 0;
            at.attract_scale = 10.0;
            at.attract_threshold = 100.0;
            ps.ops.push_back(at);
            ps.parts[0].alive = true;
            ps.parts[0].px = 5.0;
            ps.parts[0].py = 0.0;
            ps.parts[0].life = 10.0;
            fb_p_step(ps, 0.1);
            if (std::fabs(ps.parts[0].vx + 1.0) > 1e-9 || std::fabs(ps.parts[0].vy) > 1e-9 ||
                std::fabs(ps.parts[0].px - 4.9) > 1e-9)
                return -85;

            /* turbulence: one step adds noise_field * speed * mask * dt to velocity */
            ParticleSystem ts;
            ts.max = 4;
            ts.noise_seed = 0x123456789abcdefull;
            fb_p_reset(ts);
            ts.burst_done = true;
            ParticleOp tb;
            tb.kind = ParticleOp::Turbulence;
            tb.turb_scale = 0.1;
            tb.turb_timescale = 1.0;
            tb.turb_speed[0] = tb.turb_speed[1] = 10.0;
            tb.turb_phase[0] = tb.turb_phase[1] = 0.25;
            tb.mask[0] = 1.0;
            tb.mask[1] = 0.0;
            tb.mask[2] = 0.0;
            ts.ops.push_back(tb);
            ts.parts[0].alive = true;
            ts.parts[0].px = 2.0;
            ts.parts[0].py = 3.0;
            ts.parts[0].life = 10.0;
            ts.parts[0].seed = 777;
            fb_p_step(ts, 0.1);
            double push[3] = {0, 0, 0};
            fb_noise_field(ts.noise_seed, 0.2, 0.3, 0.25, push);
            if (std::fabs(ts.parts[0].vx - push[0]) > 1e-9 || std::fabs(ts.parts[0].vy) > 1e-9 ||
                std::fabs(ts.parts[0].px - (2.0 + push[0] * 0.1)) > 1e-9)
                return -86;

            /* turbulentvelocityrandom: burst 1 at sim_clock 0 -> forward rotated by offset + scale*pi*noise */
            ParticleSystem us;
            us.max = 4;
            us.noise_seed = 0xfeedfacecafebeefull;
            ParticleEmitter em;
            em.shape = 0;
            em.rate = 0.0;
            em.burst = 1;
            em.min[0] = em.min[1] = 0.0;
            em.max[0] = em.max[1] = 0.0;
            us.emitters.push_back(em);
            us.spawn.has_turbulent = true;
            us.spawn.turb_forward[0] = 1.0;
            us.spawn.turb_forward[1] = 0.0;
            us.spawn.turb_forward[2] = 0.0;
            us.spawn.turb_offset = 0.0;
            us.spawn.turb_scale = 1.0;
            us.spawn.turb_speed[0] = us.spawn.turb_speed[1] = 5.0;
            us.spawn.turb_phase[0] = us.spawn.turb_phase[1] = 0.0;
            us.spawn.turb_timescale = 1.0;
            fb_p_reset(us);
            fb_p_step(us, 0.1);
            double swing = fb_noise3(us.noise_seed, 0.0, 0.5, 0.5);
            double turn = 3.14159265358979323846 * swing;
            if (!us.parts[0].alive || std::fabs(us.parts[0].vx - 5.0 * std::cos(turn)) > 1e-9 ||
                std::fabs(us.parts[0].vy - 5.0 * std::sin(turn)) > 1e-9 ||
                std::fabs(us.parts[0].px - 0.1 * 5.0 * std::cos(turn)) > 1e-9)
                return -87;
        }
        /* M3.2j particle instanceoverride scripts evaluated at spawn/step time. */
        {
            const char *doc =
                "{\"value\":1.0,\"script\":\"export function update(value) { return 0.5 + 2.0 * engine.runtime; }\"}";
            Json j;
            std::string err;
            Diag dg;
            if (!fb_parse_json((const uint8_t *)doc, strlen(doc), j, err)) return -99;
            PropScript sc;
            if (!fb_compile_script(&j, "t", "override.size", sc, dg)) return -99;
            ParticleSystem ps;
            ps.max = 4;
            ps.ov_size = 1.0;
            ps.sc_ov_size = sc;
            ParticleEmitter em;
            em.shape = 0;
            em.rate = 0.0;
            em.burst = 0;
            em.min[0] = em.min[1] = 0.0;
            em.max[0] = em.max[1] = 0.0;
            ps.emitters.push_back(em);
            ps.spawn.size = {2.0, 2.0, 1.0};
            ps.spawn.life = {1.0, 1.0, 1.0};
            ps.spawn.alpha = {1.0, 1.0, 1.0};
            ps.spawn.color = {{1, 1, 1}, {1, 1, 1}, 1.0};
            fb_p_reset(ps);
            ps.burst_done = true;
            ps.script_now = 0.5;
            ParticleOv ov = fb_p_eval_ov(ps, ps.script_now);
            if (std::fabs(ov.size - 1.5) > 1e-9) return -99;
            if (!fb_p_spawn_one(ps, 0)) return -99;
            if (std::fabs(ps.parts[0].size - 3.0) > 1e-9) return -100;
            ps.sc_ov_size.prog.reset();
            ps.ov_size = 0.25;
            ps.script_now = 0.7;
            ov = fb_p_eval_ov(ps, 0.7);
            if (std::fabs(ov.size - 0.25) > 1e-9) return -100;
        }
        /* M3.2a text fixture: GDI-rasterized text layers (white multi-line + red label). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-text";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "text layer skipped") != nullptr) {
                    fb_win_scene_close(fx);
                    return -75;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -76;
                }
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                int white = 0, red = 0;
                for (int y = 0; y < H; y++) {
                    for (int x = 0; x < W; x++) {
                        int B = at(x, y, 0), G = at(x, y, 1), R = at(x, y, 2);
                        if (x >= 8 && x < 56 && y < 34 && R > 190 && G > 190 && B > 190) white++;
                        if (x >= 34 && x < 63 && y >= 20 && R > 170 && G < 100 && B < 100) red++;
                    }
                }
                if (white < 40) {
                    fb_win_scene_close(fx);
                    return -76;
                }
                if (red < 10) {
                    fb_win_scene_close(fx);
                    return -77;
                }
                fb_win_scene_close(fx);
            }
        }
        /* M3.2h SceneScript subset fixture (origin/alpha/visible/loop scripts + bad script diag). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-script";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "alpha script ignored") == nullptr) {
                    fb_win_scene_close(fx);
                    return -90;
                }
                if (!fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -90;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> a((size_t)W * H * 4), b((size_t)W * H * 4);
                auto at = [&](const std::vector<uint8_t> &img, int x, int y, int ch) {
                    return (int)img[((size_t)y * W + x) * 4 + ch];
                };
                auto close_to = [](int got, int want, int tol) { return std::abs(got - want) <= tol; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, a.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -91;
                }
                fb_win_scene_set_time(fx, 0.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, b.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -91;
                }
                /* t=0: wave yellow at (10,8); fader blue at (30,8); blink green at (50,8);
                 * loop white at (20,24); badscript magenta at (40,24) */
                if (at(a, 10, 8, 2) < 230 || at(a, 10, 8, 1) < 230 || at(a, 10, 8, 0) > 60) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (!close_to(at(a, 30, 8, 2), 51, 4) || !close_to(at(a, 30, 8, 1), 153, 4) || !close_to(at(a, 30, 8, 0), 255, 4)) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (at(a, 50, 8, 1) < 230 || at(a, 50, 8, 2) > 80) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (at(a, 20, 24, 2) < 230 || at(a, 20, 24, 1) < 230 || at(a, 20, 24, 0) < 230) {
                    fb_win_scene_close(fx);
                    return -93;
                }
                if (at(a, 40, 24, 2) < 230 || at(a, 40, 24, 0) < 230 || at(a, 40, 24, 1) > 80) {
                    fb_win_scene_close(fx);
                    return -93;
                }
                /* t=0.5: wave moved to x=16; fader alpha 0.75 -> (45,128,211); blink hidden;
                 * loop moved to x=22 (validate let/for/if/index); old positions clear */
                if (!close_to(at(b, 10, 8, 2), 26, 4) || !close_to(at(b, 10, 8, 1), 51, 4) || !close_to(at(b, 10, 8, 0), 77, 4)) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (at(b, 16, 8, 2) < 230 || at(b, 16, 8, 1) < 230 || at(b, 16, 8, 0) > 60) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (!close_to(at(b, 30, 8, 2), 45, 4) || !close_to(at(b, 30, 8, 1), 128, 4) || !close_to(at(b, 30, 8, 0), 211, 4)) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (!close_to(at(b, 50, 8, 2), 26, 4) || !close_to(at(b, 50, 8, 1), 51, 4) || !close_to(at(b, 50, 8, 0), 77, 4)) {
                    fb_win_scene_close(fx);
                    return -92;
                }
                if (!close_to(at(b, 20, 24, 2), 26, 4) || !close_to(at(b, 20, 24, 1), 51, 4)) {
                    fb_win_scene_close(fx);
                    return -93;
                }
                if (at(b, 22, 24, 2) < 230 || at(b, 22, 24, 1) < 230 || at(b, 22, 24, 0) < 230) {
                    fb_win_scene_close(fx);
                    return -93;
                }
                if (at(b, 40, 24, 2) < 230 || at(b, 40, 24, 0) < 230 || at(b, 40, 24, 1) > 80) {
                    fb_win_scene_close(fx);
                    return -93;
                }
                fb_win_scene_close(fx);
            }
        }
        /* M3.2k particle child systems: static (red at 10,18), eventspawn (green),
         * eventfollow (yellow), eventdeath (blue) around the root at (32,18). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-kids";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "child particle system") != nullptr) {
                    fb_win_scene_close(fx);
                    return -101;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> a((size_t)W * H * 4), b((size_t)W * H * 4);
                auto at = [&](const std::vector<uint8_t> &img, int x, int y, int ch) {
                    return (int)img[((size_t)y * W + x) * 4 + ch];
                };
                fb_win_scene_set_time(fx, 0.6);
                if (fb_win_scene_compose(fx, 0.0, 0.0, a.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -101;
                }
                fb_win_scene_set_time(fx, 1.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, b.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -101;
                }
                if (!(at(a, 10, 18, 2) > 170 && at(a, 10, 18, 1) < 110 && at(a, 10, 18, 0) < 110) ||
                    !(at(b, 10, 18, 2) > 170 && at(b, 10, 18, 1) < 110 && at(b, 10, 18, 0) < 110)) {
                    fb_win_scene_close(fx);
                    return -102;
                }
                /* world positions: spawn green at (22,10), death blue at (42,10), follow
                 * yellow at (22,26); root white at (32,18); static red at (10,18). */
                int green = 0, yellow = 0, blue = 0;
                for (int py = 20; py < 32; py++) {
                    for (int px = 16; px < 28; px++) {
                        int B = at(a, px, py, 0), G = at(a, px, py, 1), R = at(a, px, py, 2);
                        if (G > 160 && R < 120 && B < 140) green++;
                    }
                    for (int px = 36; px < 48; px++) {
                        int B = at(b, px, py, 0), G = at(b, px, py, 1), R = at(b, px, py, 2);
                        if (B > 160 && R < 120 && G < 140) blue++;
                    }
                }
                for (int py = 6; py < 14; py++) {
                    for (int px = 16; px < 28; px++) {
                        int B = at(a, px, py, 0), G = at(a, px, py, 1), R = at(a, px, py, 2);
                        if (R > 180 && G > 180 && B < 130) yellow++;
                    }
                }
                if (green < 2) {
                    fb_win_scene_close(fx);
                    return -103;
                }
                if (yellow < 2) {
                    fb_win_scene_close(fx);
                    return -104;
                }
                if (blue < 2) {
                    fb_win_scene_close(fx);
                    return -105;
                }
                fb_win_scene_close(fx);
            }
        }
        /* M3.2l SceneScript context: project.json userProperties, scriptproperties user binding,
         * thisLayer/thisScene in layer, effect and particle override scripts. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-props";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "script ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -106;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                fb_win_scene_set_time(fx, 0.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -106;
                }
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                /* accent-layer (6,8): engine.userProperties.accent -> red (240,30,30) */
                if (!(at(6, 8, 2) > 220 && at(6, 8, 1) < 60 && at(6, 8, 0) < 60)) {
                    fb_win_scene_close(fx);
                    return -107;
                }
                /* bound-layer (16,8): scriptproperty {user:"spark"} -> cyan (30,240,250) */
                if (!(at(16, 8, 0) > 220 && at(16, 8, 1) > 210 && at(16, 8, 2) < 70)) {
                    fb_win_scene_close(fx);
                    return -108;
                }
                /* thislayer-layer: origin shifted +4 by thisLayer.origin/alpha -> green at (30,8), none at (26,8) */
                if (!(at(30, 8, 1) > 220 && at(30, 8, 2) < 90 && at(30, 8, 0) < 90)) {
                    fb_win_scene_close(fx);
                    return -109;
                }
                if (at(26, 8, 1) > 160 || at(26, 8, 2) > 120) {
                    fb_win_scene_close(fx);
                    return -109;
                }
                /* thisscene-layer (46,8): [64/640, 36/36, 0.5+0.5*0.3] -> (B=166,G=255,R=26) */
                if (!(at(46, 8, 1) > 235 && at(46, 8, 0) > 145 && at(46, 8, 0) < 185 && at(46, 8, 2) < 60)) {
                    fb_win_scene_close(fx);
                    return -110;
                }
                /* fx-prop (6,18): brightness script = boost*0.5 = 0.8 on white -> ~204 */
                if (std::abs(at(6, 18, 2) - 204) > 6 || std::abs(at(6, 18, 1) - 204) > 6 ||
                    std::abs(at(6, 18, 0) - 204) > 6) {
                    fb_win_scene_close(fx);
                    return -111;
                }
                /* sparkle (52,18): particle colorn override uses userProperties.spark & thisScene.width -> cyan */
                int cyan = 0;
                for (int py = 14; py < 22; py++) {
                    for (int px = 48; px < 56; px++) {
                        if (at(px, py, 0) > 170 && at(px, py, 1) > 190 && at(px, py, 2) < 120) cyan++;
                    }
                }
                if (cyan < 2) {
                    fb_win_scene_close(fx);
                    return -112;
                }
                fb_win_scene_close(fx);
            } else {
                return -106;
            }
        }
        /* M3.2m audio reactivity: PCM feed -> FFT bands -> audio.bass/mid/treble/level scripts. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-audio";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "script ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                const int W = 64, H = 36;
                const int rate = 48000;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto compose = [&]() {
                    fb_win_scene_set_time(fx, 0.0);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                /* stereo interleaved sine at 100 Hz, amplitude 0.5, 4096 frames (4 windows) */
                auto feed_sine = [&](double hz, double amp, int frames, int channels) {
                    std::vector<float> pcm((size_t)frames * (size_t)channels);
                    for (int f = 0; f < frames; f++) {
                        float s = (float)(amp * std::sin(2.0 * 3.14159265358979323846 * hz * (double)f / (double)rate));
                        for (int c = 0; c < channels; c++) pcm[(size_t)f * (size_t)channels + (size_t)c] = s;
                    }
                    return fb_win_scene_audio_feed(fx, pcm.data(), frames, channels, rate);
                };
                auto feed_silence = [&](int frames) {
                    std::vector<float> pcm((size_t)frames, 0.0f);
                    return fb_win_scene_audio_feed(fx, pcm.data(), frames, 1, rate);
                };
                if (fb_win_scene_audio_feed(fx, nullptr, 16, 1, rate) == 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                if (feed_sine(100.0, 0.5, 4096, 2) != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                double got[4] = {0, 0, 0, 0};
                if (fb_win_scene_audio_get(fx, got) != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                /* 100 Hz: bass ~0.5, level ~0.707 -> (B=?) bands in 0..1 */
                if (got[0] < 0.3 || got[0] > 0.8 || got[1] > 0.1 || got[2] > 0.1 || got[3] < 0.55 || got[3] > 0.85) {
                    fb_win_scene_close(fx);
                    return -119;
                }
                if (compose() != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                /* bass-bar at (10,18): red channel from audio.bass (~128), G/B from 0.1 (~26) */
                if (!(at(10, 18, 2) > 70 && at(10, 18, 1) < 60 && at(10, 18, 0) < 60)) {
                    fb_win_scene_close(fx);
                    return -114;
                }
                /* mid/treble bars dark */
                if (at(32, 18, 1) > 60 || at(54, 18, 0) > 60) {
                    fb_win_scene_close(fx);
                    return -115;
                }
                /* lvl-bar at pixel (32,30) [world 32,6]: engine.audio.level ~0.69 -> grey ~176 */
                for (int ch = 0; ch < 3; ch++) {
                    if (at(32, 30, ch) < 150 || at(32, 30, ch) > 210) {
                        fb_win_scene_close(fx);
                        return -117;
                    }
                }
                /* key-bar at pixel (10,30) [world 10,6]: audio["bass"] in red channel */
                if (!(at(10, 30, 2) > 70 && at(10, 30, 1) < 60 && at(10, 30, 0) < 60)) {
                    fb_win_scene_close(fx);
                    return -120;
                }
                /* 1 kHz, 8192 frames: mid rises, bass decays below threshold */
                if (feed_sine(1000.0, 0.5, 8192, 1) != 0 || compose() != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                if (!(at(32, 18, 1) > 70 && at(32, 18, 2) < 60 && at(32, 18, 0) < 60)) {
                    fb_win_scene_close(fx);
                    return -115;
                }
                if (at(10, 18, 2) > 65 || at(54, 18, 0) > 65) {
                    fb_win_scene_close(fx);
                    return -116;
                }
                /* 6 kHz, 8192 frames: treble rises, mid decays */
                if (feed_sine(6000.0, 0.5, 8192, 1) != 0 || compose() != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                if (!(at(54, 18, 0) > 70 && at(54, 18, 1) < 60 && at(54, 18, 2) < 60)) {
                    fb_win_scene_close(fx);
                    return -116;
                }
                if (at(32, 18, 1) > 65 || at(10, 18, 2) > 65) {
                    fb_win_scene_close(fx);
                    return -118;
                }
                /* silence, 8192 frames: all bands and level decay to near zero */
                if (feed_silence(8192) != 0 || compose() != 0) {
                    fb_win_scene_close(fx);
                    return -113;
                }
                if (at(54, 18, 0) > 60 || at(10, 18, 2) > 60 || at(32, 30, 1) > 80) {
                    fb_win_scene_close(fx);
                    return -118;
                }
                if (fb_win_scene_audio_get(fx, got) != 0 || got[3] > 0.2) {
                    fb_win_scene_close(fx);
                    return -118;
                }
                fb_win_scene_close(fx);
            } else {
                return -113;
            }
        }
        /* M3.2n .mdl puppet warp mesh: rest-pose skinning (root stays, hand bone +3,+2). */
        {
            PuppetMesh badpm;
            Diag bd;
            const uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            if (fb_mdl_parse(junk, sizeof(junk), "junk", badpm, bd)) return -121;
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-puppet";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "puppet") != nullptr) {
                    fb_win_scene_close(fx);
                    return -121;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -121;
                }
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                /* left half (root bone, unmoved): world x 26..32, y 15..21 -> pixel (29,18) red */
                if (!(at(29, 18, 2) > 220 && at(29, 18, 1) < 40 && at(29, 18, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -122;
                }
                /* right half (hand bone, +3,+2): world x 35..41, y 17..23 -> pixel (38,16) green */
                if (!(at(38, 16, 1) > 220 && at(38, 16, 2) < 40 && at(38, 16, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -123;
                }
                /* gap between the halves and the raised right half's old footprint stay clear */
                auto clear_at = [&](int x, int y) {
                    return at(x, y, 2) < 45 && at(x, y, 1) < 75 && at(x, y, 0) < 105;
                };
                if (!clear_at(33, 18) || !clear_at(36, 20)) {
                    fb_win_scene_close(fx);
                    return -124;
                }
                /* M3.2o: rest-pose attachment tip (yellow 2x2) at world (41,20) -> pixel (40,16). */
                auto yellow_at = [&](int x, int y) {
                    return at(x, y, 2) > 200 && at(x, y, 1) > 200 && at(x, y, 0) < 80;
                };
                if (!yellow_at(40, 16)) {
                    fb_win_scene_close(fx);
                    return -125;
                }
                /* t=0.5: clip 1 "wave" loop frame 2 -> hand x=6; clip 2 "kick" mirror frame 2 ->
                 * additive delta 0. Right half moves to world x 38..44: pixel (41,16) green;
                 * the attached tip follows the hand to pixel (43,16); (40,16) is now green. */
                fb_win_scene_set_time(fx, 0.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -125;
                }
                if (!(at(41, 16, 1) > 220 && at(41, 16, 2) < 40 && at(41, 16, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -126;
                }
                if (!yellow_at(43, 16) || !(at(40, 16, 1) > 220 && at(40, 16, 2) < 40)) {
                    fb_win_scene_close(fx);
                    return -127;
                }
                /* bone world x across clips: t=0.25 -> 4.5 - 1 = 3.5; t=0.5 -> 6.0;
                 * t=0.75 -> 7.5 - 1 = 6.5; t=1.0 -> 9.0; attached child world = 32 + x + 6. */
                const double check_t[4] = {0.25, 0.5, 0.75, 1.0};
                const double check_x[4] = {3.5, 6.0, 6.5, 9.0};
                for (int ci = 0; ci < 4; ci++) {
                    fb_win_scene_set_time(fx, check_t[ci]);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 || !fx->animated ||
                        fx->eval_layers.size() < 2 || !fx->eval_layers[0].pose ||
                        fx->eval_layers[0].pose->bone_world.size() < 2) {
                        fb_win_scene_close(fx);
                        return -128;
                    }
                    const Mat4 &hand = fx->eval_layers[0].pose->bone_world[1];
                    if (std::fabs(hand.m[12] - check_x[ci]) > 1e-3 || std::fabs(hand.m[13] - 2.0) > 1e-3) {
                        fb_win_scene_close(fx);
                        return -128;
                    }
                    if (std::fabs(fx->eval_layers[1].world.tx - (32.0 + check_x[ci] + 6.0)) > 1e-3 ||
                        std::fabs(fx->eval_layers[1].world.ty - 20.0) > 1e-3) {
                        fb_win_scene_close(fx);
                        return -128;
                    }
                }
                fb_win_scene_close(fx);
            } else {
                return -121;
            }
        }
        /* M3.2p SceneScript control of puppet animation layers (we-anim fixture). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-anim";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "script ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -129;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto green = [&](int x, int y) { return at(x, y, 1) > 200 && at(x, y, 2) < 60 && at(x, y, 0) < 60; };
                auto step = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                /* t=0: pause + setFrame(1) -> hand x=6 -> right half world x 20..26 -> (23,16) green;
                 * the default frame 0 footprint (17..23) at (19,16) is not covering the pixel. */
                if (step(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(23, 16) || at(19, 16, 1) > 200) {
                    fb_win_scene_close(fx);
                    return -130;
                }
                /* t=0.25: play() resumes from the held frame 1 (still x=6). */
                if (step(0.25) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(23, 16)) {
                    fb_win_scene_close(fx);
                    return -131;
                }
                /* t=0.5: setFrame(2) -> hand x=9 -> right half world 23..29: (28,16) green, (21,16) clear. */
                if (step(0.5) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(28, 16) || green(21, 16)) {
                    fb_win_scene_close(fx);
                    return -132;
                }
                /* t=0.7: stop() reverts to frame 0 -> right half 17..23: (20,16) green, (28,16) clear. */
                if (step(0.7) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(20, 16) || green(28, 16)) {
                    fb_win_scene_close(fx);
                    return -133;
                }
                /* t=1.0 play() restarts from frame 0; t=1.2 advances to frame 0.4 -> hand x=4.2,
                 * right half world 18.2..24.2: (23,16) green, (24,16) clear. */
                if (step(1.0) != 0 || step(1.2) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(23, 16) || green(24, 16)) {
                    fb_win_scene_close(fx);
                    return -134;
                }
                /* t=1.5: stop + setFrame(2) + blend=0.5 -> hand x = 3 + (9-3)*0.5 = 6 -> right half 20..26:
                 * (24,16) green, (28,16) clear (blend 1 would reach x 29). */
                if (step(1.5) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(24, 16) || green(28, 16)) {
                    fb_win_scene_close(fx);
                    return -135;
                }
                /* t=1.8 resets blend=1, rate=2 and plays from frame 0; t=2.2 -> frame 1.6 -> hand x=7.8,
                 * right half world 21.8..27.8: (27,16) green, (20,16) clear (rate 1 would stay <= 25.4). */
                if (step(1.8) != 0 || step(2.2) != 0) {
                    fb_win_scene_close(fx);
                    return -137;
                }
                if (!green(27, 16) || green(20, 16)) {
                    fb_win_scene_close(fx);
                    return -136;
                }
                fb_win_scene_close(fx);
            } else {
                return -129;
            }
        }
        /* M3.2q: blendin/blendout fades and rate/blend timeline bindings (we-fade fixture). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-fade";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto green = [&](int x, int y) { return at(x, y, 1) > 200 && at(x, y, 2) < 60 && at(x, y, 0) < 60; };
                auto compose = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                auto hand_x = [&](size_t li, double want, int code) {
                    if (!fx->animated || fx->eval_layers.size() < li + 1 || !fx->eval_layers[li].pose ||
                        fx->eval_layers[li].pose->bone_world.size() < 2) {
                        fb_win_scene_close(fx);
                        return code;
                    }
                    const double got = fx->eval_layers[li].pose->bone_world[1].m[12];
                    return std::fabs(got - want) <= 1e-3 ? 0 : code;
                };
                /* fader: fadein+fadeout blendtime 0.25, single clip (fps 2, 4 frames, kf x 6,9,9,6,6). */
                /* t=0: fade-in weight 0 -> base hand x=3 -> right half 17..23: (20,16) green, (25,16) clear. */
                if (compose(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (!green(20, 16) || green(25, 16)) {
                    fb_win_scene_close(fx);
                    return -139;
                }
                if (int rc = hand_x(0, 3.0, -139)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.125: fade-in 0.5; frame 0.25 -> kf 6.75 -> hand = 3 + 3.75*0.5 = 4.875. */
                if (compose(0.125) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (int rc = hand_x(0, 4.875, -140)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.25: fade-in 1; frame 0.5 -> kf 7.5 -> hand 7.5; right half 21.5..27.5. */
                if (compose(0.25) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (!green(24, 16) || green(20, 16)) {
                    fb_win_scene_close(fx);
                    return -141;
                }
                if (int rc = hand_x(0, 7.5, -141)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.0: frame 2 -> kf 9, no fade -> hand 9; right half 23..29: (28,16) green, (21,16) clear. */
                if (compose(1.0) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (!green(28, 16) || green(21, 16)) {
                    fb_win_scene_close(fx);
                    return -142;
                }
                if (int rc = hand_x(0, 9.0, -142)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.875: fade-out 0.5; kf 6 -> hand = 3 + 3*0.5 = 4.5; t=2.0 and later: weight 0 -> 3.0. */
                if (compose(1.875) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (int rc = hand_x(0, 4.5, -143)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                if (compose(2.0) != 0 || compose(2.5) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (int rc = hand_x(0, 3.0, -143)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* ramper: rate timeline 1->2, blend timeline 0.5->1.0 over 2 s (fps 10, length 20). */
                /* t=0.5: rate 1.25, blend 0.625, raw frame 1.25 -> kf 6.75 -> hand = 3 + 3.75*0.625 = 5.34375;
                 * right half 53.34375..59.34375: (57,16) green, (52,16) clear. */
                if (compose(0.5) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (!green(57, 16) || green(52, 16)) {
                    fb_win_scene_close(fx);
                    return -144;
                }
                if (int rc = hand_x(1, 5.34375, -144)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.0: rate 1.5, blend 0.75, raw frame 3.0 -> kf 12 -> hand = 3 + 9*0.75 = 9.75;
                 * right half 57.75..63.75: (60,16) green, (55,16) clear. */
                if (compose(1.0) != 0) {
                    fb_win_scene_close(fx);
                    return -138;
                }
                if (!green(60, 16) || green(55, 16)) {
                    fb_win_scene_close(fx);
                    return -144;
                }
                if (int rc = hand_x(1, 9.75, -144)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                fb_win_scene_close(fx);
            } else {
                return -138;
            }
        }
        /* M3.2r channelmap submesh overlay: MDLV kind-2 quad blended by MDLA extra track 0. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-channel";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "skipped") != nullptr || strstr(diag, "ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto compose = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                auto chan_weight = [&](double want, int code) {
                    if (!fx->animated || fx->eval_layers.empty() || !fx->eval_layers[0].pose ||
                        fx->eval_layers[0].pose->ch_weight.empty()) {
                        fb_win_scene_close(fx);
                        return code;
                    }
                    return std::fabs(fx->eval_layers[0].pose->ch_weight[0] - want) <= 1e-3 ? 0 : code;
                };
                /* t=0: extra track weight 0 -> only the primary mesh: (28,17) red, (26,17) red, (38,17) green. */
                if (compose(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                if (!(at(28, 17, 2) > 220 && at(28, 17, 1) < 40 && at(28, 17, 0) < 40) ||
                    !(at(26, 17, 2) > 220 && at(26, 17, 1) < 40 && at(26, 17, 0) < 40) ||
                    !(at(38, 17, 1) > 220 && at(38, 17, 2) < 40 && at(38, 17, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -146;
                }
                if (int rc = chan_weight(0.0, -146)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.75: raw frame 1.5 -> weight 0.5 between extra frames (0 -> 1): solid blue overlay
                 * at 50% over red primary -> (R~128, G~0, B~128) at (28,17). */
                if (compose(0.75) != 0) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                {
                    const int R = at(28, 17, 2), G = at(28, 17, 1), B = at(28, 17, 0);
                    if (R < 114 || R > 142 || B < 114 || B > 142 || G > 20) {
                        fb_win_scene_close(fx);
                        return -147;
                    }
                }
                if (int rc = chan_weight(0.5, -147)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.0: extra frame 2 -> weight 1: overlay quad (world x 27..31, y 16..20) blue at (28,17);
                 * primary outside the overlay stays red at (26,17) and green at (38,17). */
                if (compose(1.0) != 0) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                if (!(at(28, 17, 0) > 200 && at(28, 17, 2) < 40 && at(28, 17, 1) < 40) ||
                    !(at(26, 17, 2) > 220 && at(26, 17, 1) < 40 && at(26, 17, 0) < 40) ||
                    !(at(38, 17, 1) > 220 && at(38, 17, 2) < 40 && at(38, 17, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -148;
                }
                if (int rc = chan_weight(1.0, -148)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.5: extra frame 3 -> still weight 1 (blue); t=2.0 loops to frame 0 -> weight 0 (red again). */
                if (compose(1.5) != 0) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                if (!(at(28, 17, 0) > 200 && at(28, 17, 2) < 40)) {
                    fb_win_scene_close(fx);
                    return -149;
                }
                if (compose(2.0) != 0) {
                    fb_win_scene_close(fx);
                    return -145;
                }
                if (!(at(28, 17, 2) > 220 && at(28, 17, 0) < 40 && at(28, 17, 1) < 40)) {
                    fb_win_scene_close(fx);
                    return -149;
                }
                if (int rc = chan_weight(0.0, -149)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                fb_win_scene_close(fx);
            } else {
                return -145;
            }
        }
        /* M3.2s clean-room state machine + 1D blend parameter on a puppet animation layer. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-sm";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "statemachine") != nullptr || strstr(diag, "ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto green = [&](int x, int y) { return at(x, y, 1) > 200 && at(x, y, 2) < 60 && at(x, y, 0) < 60; };
                auto compose = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                auto hand_x = [&](double want, int code) {
                    if (!fx->animated || fx->eval_layers.empty() || !fx->eval_layers[0].pose ||
                        fx->eval_layers[0].pose->bone_world.size() < 2) {
                        fb_win_scene_close(fx);
                        return code;
                    }
                    const double got = fx->eval_layers[0].pose->bone_world[1].m[12];
                    return std::fabs(got - want) <= 1e-3 ? 0 : code;
                };
                /* t=0: idle state via blend "idleblend", reach set to 0.5 by the script -> hand x = 6;
                 * right half world 22..28 -> (25,16) green; left half (13,18) red; script self-checks pass. */
                if (compose(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (!green(25, 16) || !(at(13, 18, 2) > 220 && at(13, 18, 1) < 40)) {
                    fb_win_scene_close(fx);
                    return -151;
                }
                if (int rc = hand_x(6.0, -151)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.3: requestTarget("wave") -> transition idle->wave starts, u=0 -> still x=6. */
                if (compose(0.3) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (int rc = hand_x(6.0, -152)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.425: blend 0.25 s, elapsed 0.125 -> u=0.5 -> 6 + (9-6)*0.5 = 7.5. */
                if (compose(0.425) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (int rc = hand_x(7.5, -153)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=0.6: transition finished -> wave state x=9; right half world 25..31 -> (28,16) green,
                 * (22,16) no longer green. */
                if (compose(0.6) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (!green(28, 16) || green(22, 16)) {
                    fb_win_scene_close(fx);
                    return -154;
                }
                if (int rc = hand_x(9.0, -154)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.0: wave (single clip, 1 s at fps 2) still running -> x=9; t=1.4: wave completed,
                 * completion transition wave->idle begins (u=0) -> x=9. */
                if (compose(1.0) != 0 || compose(1.4) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (int rc = hand_x(9.0, -155)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.6: script reset "reach" to 0 -> idle x=3; blend u=0.8 -> 9*0.2 + 3*0.8 = 4.2. */
                if (compose(1.6) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (int rc = hand_x(4.2, -156)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                /* t=1.8: blend finished -> idle x=3; right half world 19..25 -> (20,16) green, (25,16) clear. */
                if (compose(1.8) != 0) {
                    fb_win_scene_close(fx);
                    return -150;
                }
                if (!green(20, 16) || green(25, 16)) {
                    fb_win_scene_close(fx);
                    return -157;
                }
                if (int rc = hand_x(3.0, -157)) {
                    fb_win_scene_close(fx);
                    return rc;
                }
                fb_win_scene_close(fx);
            } else {
                return -150;
            }
        }
        /* M3.2t native stock color effects: hue, saturation, contrast, colorize (+ timeline/script). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-color";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -158;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto compose = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                if (compose(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -158;
                }
                /* hue 120 deg on pure red -> green (8,10). */
                if (!(at(8, 10, 1) > 230 && at(8, 10, 2) < 25 && at(8, 10, 0) < 25)) {
                    fb_win_scene_close(fx);
                    return -159;
                }
                /* saturation 0 on (0.8,0.2,0.2) -> gray luma 0.3794 (~97) at (24,10). */
                if (!near3(24, 10, 97, 97, 97, 5)) {
                    fb_win_scene_close(fx);
                    return -160;
                }
                /* contrast 2 on (0.6,0.4,0.2) -> (0.7,0.3,0.0) ~ (179,77,0) at (40,10). */
                if (!near3(40, 10, 179, 77, 0, 5)) {
                    fb_win_scene_close(fx);
                    return -161;
                }
                /* colorize (1,0.5,0) strength 1 on white -> (255,128,0) at (56,10). */
                if (!near3(56, 10, 255, 128, 0, 5)) {
                    fb_win_scene_close(fx);
                    return -162;
                }
                /* saturation timeline at t=0 -> gray at (24,18); hue script at t=0 -> red at (40,18);
                 * hue 120 on yellow -> cyan at (56,18). */
                if (!near3(24, 18, 97, 97, 97, 5)) {
                    fb_win_scene_close(fx);
                    return -163;
                }
                if (!(at(40, 18, 2) > 230 && at(40, 18, 1) < 25 && at(40, 18, 0) < 25)) {
                    fb_win_scene_close(fx);
                    return -164;
                }
                if (!(at(56, 18, 2) < 25 && at(56, 18, 1) > 230 && at(56, 18, 0) > 230)) {
                    fb_win_scene_close(fx);
                    return -165;
                }
                /* t=1.0: saturation timeline reaches 1 -> original (204,51,51); hue script 120 -> green. */
                if (compose(1.0) != 0) {
                    fb_win_scene_close(fx);
                    return -158;
                }
                if (!near3(24, 18, 204, 51, 51, 5)) {
                    fb_win_scene_close(fx);
                    return -166;
                }
                if (!(at(40, 18, 1) > 230 && at(40, 18, 2) < 25 && at(40, 18, 0) < 25)) {
                    fb_win_scene_close(fx);
                    return -167;
                }
                if (!(at(8, 10, 1) > 230 && at(8, 10, 2) < 25)) {
                    fb_win_scene_close(fx);
                    return -167;
                }
                fb_win_scene_close(fx);
            } else {
                return -158;
            }
        }
        /* M3.2u native stock effects: Invert, Vibrance, Levels (+ script/timeline bindings). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-fx2";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -168;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto compose = [&](double t) {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H);
                };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                if (compose(0.0) != 0) {
                    fb_win_scene_close(fx);
                    return -168;
                }
                /* invert amount 1 on (0.2,0.4,0.8) -> (0.8,0.6,0.2) = (204,153,51) at (8,10). */
                if (!near3(8, 10, 204, 153, 51, 4)) {
                    fb_win_scene_close(fx);
                    return -169;
                }
                /* vibrance 0.5 on (0.6,0.4,0.4) -> (167,96,96) at (24,10). */
                if (!near3(24, 10, 167, 96, 96, 5)) {
                    fb_win_scene_close(fx);
                    return -170;
                }
                /* levels black 0.2 white 0.8 on (0.5,0.3,0.9) -> (128,43,255) at (40,10). */
                if (!near3(40, 10, 128, 43, 255, 5)) {
                    fb_win_scene_close(fx);
                    return -171;
                }
                /* t=0: invert script amount 0 -> (51,102,204) at (56,10); vibrance timeline 0 ->
                 * (153,102,102) at (8,18). */
                if (!near3(56, 10, 51, 102, 204, 4) || !near3(8, 18, 153, 102, 102, 4)) {
                    fb_win_scene_close(fx);
                    return -172;
                }
                /* t=1: invert script amount 1 -> (204,153,51); vibrance timeline 0.5 -> (167,96,96). */
                if (compose(1.0) != 0) {
                    fb_win_scene_close(fx);
                    return -168;
                }
                if (!near3(56, 10, 204, 153, 51, 4) || !near3(8, 18, 167, 96, 96, 5)) {
                    fb_win_scene_close(fx);
                    return -173;
                }
                /* t=0.5: invert amount 0.5 -> flat (128,128,128) at (56,10). */
                if (compose(0.5) != 0) {
                    fb_win_scene_close(fx);
                    return -168;
                }
                if (!near3(56, 10, 128, 128, 128, 4)) {
                    fb_win_scene_close(fx);
                    return -174;
                }
                fb_win_scene_close(fx);
            } else {
                return -168;
            }
        }
        /* M3.2v native stock effects: Sepia, Temperature, Posterize, Threshold. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-fx3";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -175;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -175;
                }
                /* sepia amount 1 on (0.8,0.6,0.4) -> (217,193,150) at (8,10). */
                if (!near3(8, 10, 217, 193, 150, 4)) {
                    fb_win_scene_close(fx);
                    return -176;
                }
                /* temperature 0.4 on gray 0.5 -> (153,128,102) at (24,10). */
                if (!near3(24, 10, 153, 128, 102, 4)) {
                    fb_win_scene_close(fx);
                    return -177;
                }
                /* posterize 4 levels on (0.37,0.62,0.88) -> (85,170,255) at (40,10). */
                if (!near3(40, 10, 85, 170, 255, 4)) {
                    fb_win_scene_close(fx);
                    return -178;
                }
                /* threshold 0.5: dark color (luma 0.35) -> black at (56,10); light color -> white at (56,18). */
                if (!(at(56, 10, 2) <= 4 && at(56, 10, 1) <= 4 && at(56, 10, 0) <= 4)) {
                    fb_win_scene_close(fx);
                    return -179;
                }
                if (!(at(56, 18, 2) >= 251 && at(56, 18, 1) >= 251 && at(56, 18, 0) >= 251)) {
                    fb_win_scene_close(fx);
                    return -179;
                }
                /* sepia 1 then posterize 4 on gray 0.5 -> (170,170,85) at (40,18). */
                if (!near3(40, 18, 170, 170, 85, 4)) {
                    fb_win_scene_close(fx);
                    return -180;
                }
                fb_win_scene_close(fx);
            } else {
                return -175;
            }
        }
        /* M3.2w directional blur (single-pass spatial blur along an angle) on solids. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-blur2";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -181;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -181;
                }
                /* hblur: white 6x6 square at (16.5,18) blurred +/-8 px horizontally (radius 8, 17 taps).
                 * At (20,18) and its mirror (12,18) 6 taps land inside -> alpha 6/17 over bg
                 * (0.1,0.2,0.3) -> (R~107, G~123, B~139). */
                const int r20 = at(20, 18, 2), g20 = at(20, 18, 1), b20 = at(20, 18, 0);
                const int r12 = at(12, 18, 2), g12 = at(12, 18, 1), b12 = at(12, 18, 0);
                if (r20 < 92 || r20 > 120 || g20 < 108 || g20 > 136 || b20 < 124 || b20 > 152 ||
                    std::abs(r20 - r12) > 3 || std::abs(g20 - g12) > 3 || std::abs(b20 - b12) > 3) {
                    fb_win_scene_close(fx);
                    return -182;
                }
                /* no vertical smear above/below the square: background (R~26, G~51, B~77) */
                if (at(16, 12, 2) > 40 || at(16, 12, 1) > 70 || at(16, 24, 2) > 40 || at(16, 24, 1) > 70) {
                    fb_win_scene_close(fx);
                    return -183;
                }
                /* vblur: square at (46,18) blurred +/-8 px vertically: (46,12) and (46,23) bright
                 * and symmetric; columns stay sharp: (52,18) background. */
                const int rup = at(46, 12, 2), rdn = at(46, 23, 2);
                if (rup < 92 || rup > 120 || std::abs(rup - rdn) > 3 || at(46, 12, 1) < 108 ||
                    at(46, 12, 0) < 124) {
                    fb_win_scene_close(fx);
                    return -184;
                }
                if (at(52, 18, 2) > 40 || at(52, 18, 1) > 70 || at(40, 18, 2) > 40) {
                    fb_win_scene_close(fx);
                    return -185;
                }
                fb_win_scene_close(fx);
            } else {
                return -181;
            }
        }
        /* M3.2x native Glow: blurred copy added additively, then the sharp layer on top. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-glow";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -186;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -186;
                }
                /* sharp square center (16,18): solid (0.8,1,1) opaque -> (204,255,255). */
                if (std::abs(at(16, 18, 2) - 204) > 4 || at(16, 18, 1) < 248 || at(16, 18, 0) < 248) {
                    fb_win_scene_close(fx);
                    return -187;
                }
                /* halo right of the square (22,18): blur factors 6/17 horizontal * 8/17 vertical on
                 * (0.8,1,1) added over clear (0.1,0.2,0.3) -> (59,93,119). */
                {
                    const int R = at(22, 18, 2), G = at(22, 18, 1), B = at(22, 18, 0);
                    if (R < 50 || R > 68 || G < 82 || G > 104 || B < 108 || B > 130) {
                        fb_win_scene_close(fx);
                        return -188;
                    }
                }
                /* far outside the blur band stays clear: (30,18) right, (16,4) above. */
                if (at(30, 18, 2) > 40 || at(30, 18, 1) > 70 || at(30, 18, 0) > 100 ||
                    at(16, 4, 2) > 40 || at(16, 4, 1) > 70 || at(16, 4, 0) > 100) {
                    fb_win_scene_close(fx);
                    return -189;
                }
                fb_win_scene_close(fx);
            } else {
                return -186;
            }
        }
        /* M3.2y Bloom: bright-pass threshold before blur, additive halo, sharp layer on top. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-bloom";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -190;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -190;
                }
                /* bright square center (44,18): sharp white. */
                if (at(44, 18, 2) < 250 || at(44, 18, 1) < 250 || at(44, 18, 0) < 250) {
                    fb_win_scene_close(fx);
                    return -191;
                }
                /* bright halo at (50,18): 6/17 horizontal * 8/17 vertical of white added over clear
                 * (0.1,0.2,0.3) -> (68,93,119). */
                {
                    const int R = at(50, 18, 2), G = at(50, 18, 1), B = at(50, 18, 0);
                    if (R < 60 || R > 76 || G < 85 || G > 101 || B < 111 || B > 127) {
                        fb_win_scene_close(fx);
                        return -192;
                    }
                }
                /* dim square (luma 0.6 < threshold 0.7) is dropped by the bright pass: sharp gray
                 * (153,153,153) at (16,18) but no halo: (22,18) stays clear. */
                {
                    const int R = at(16, 18, 2), G = at(16, 18, 1), B = at(16, 18, 0);
                    if (std::abs(R - 153) > 4 || std::abs(G - 153) > 4 || std::abs(B - 153) > 4) {
                        fb_win_scene_close(fx);
                        return -193;
                    }
                }
                if (at(22, 18, 2) > 40 || at(22, 18, 1) > 70 || at(22, 18, 0) > 100 ||
                    at(56, 18, 2) > 40 || at(56, 18, 1) > 70 || at(56, 18, 0) > 100) {
                    fb_win_scene_close(fx);
                    return -194;
                }
                fb_win_scene_close(fx);
            } else {
                return -190;
            }
        }
        /* M3.2z Pixelate: 8x8 block snapping over a 2x2 nearest-filtered checker texture. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-pixel";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -195;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -195;
                }
                /* block cols 24..31 sample source (28,20) = bottom-left texel (blue);
                 * block cols 32..39 sample source (36,20) = bottom-right texel (yellow). */
                if (!(at(28, 18, 0) > 230 && at(28, 18, 1) < 40 && at(28, 18, 2) < 40) ||
                    !(at(36, 18, 2) > 230 && at(36, 18, 1) > 230 && at(36, 18, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -196;
                }
                /* top rows 14..15 sample the empty block row above the layer -> clear background. */
                if (at(28, 14, 2) > 45 || at(28, 14, 1) > 70 || at(28, 14, 0) > 100 ||
                    at(36, 14, 2) > 45 || at(36, 14, 1) > 70 || at(36, 14, 0) > 100) {
                    fb_win_scene_close(fx);
                    return -197;
                }
                /* bottom rows 22..23 belong to the same block row (16..23) -> filled blue/yellow. */
                if (!(at(28, 23, 0) > 230 && at(28, 23, 1) < 40 && at(28, 23, 2) < 40) ||
                    !(at(36, 23, 2) > 230 && at(36, 23, 1) > 230 && at(36, 23, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -198;
                }
                fb_win_scene_close(fx);
            } else {
                return -195;
            }
        }
        /* M3.3a Chromatic Aberration: radial R/B channel split on a white bar. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-chroma";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -199;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -199;
                }
                /* interior col 49: R/B samples land outside the 4px bar, G stays -> pure green. */
                if (!(at(49, 18, 1) > 230 && at(49, 18, 2) < 40 && at(49, 18, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -200;
                }
                /* left fringe col 47: R shifted into the bar -> red; right fringe col 52: B shifted
                 * back into the bar edge -> blue. */
                if (!(at(47, 18, 2) > 220 && at(47, 18, 1) < 40 && at(47, 18, 0) < 40)) {
                    fb_win_scene_close(fx);
                    return -201;
                }
                if (!(at(52, 18, 0) > 200 && at(52, 18, 2) < 40 && at(52, 18, 1) < 40)) {
                    fb_win_scene_close(fx);
                    return -201;
                }
                /* far from the bar the chroma buffer is empty -> clear background stays. */
                if (at(30, 18, 2) > 45 || at(30, 18, 1) > 70 || at(30, 18, 0) > 100) {
                    fb_win_scene_close(fx);
                    return -202;
                }
                fb_win_scene_close(fx);
            } else {
                return -199;
            }
        }
        /* M3.3b SceneScript cursor input: input.* + engine.screenResolution + value.x/.y. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-input";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -203;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto red = [&](int x, int y) { return at(x, y, 2) > 230 && at(x, y, 1) < 40 && at(x, y, 0) < 40; };
                auto green = [&](int x, int y) { return at(x, y, 1) > 230 && at(x, y, 2) < 40 && at(x, y, 0) < 40; };
                auto bg = [&](int x, int y) { return at(x, y, 2) < 45 && at(x, y, 1) < 70 && at(x, y, 0) < 100; };
                fb_win_scene_set_time(fx, 0.0);
                /* Screen pixel row = 36 - world y. Default input (0,0), button up: follower at
                 * world (10,10) -> pixel (10,26); screen layer at world (6,31) -> pixel (6,5). */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -203;
                }
                if (!red(10, 26) || !green(6, 5) || !bg(40, 12)) {
                    fb_win_scene_close(fx);
                    return -204;
                }
                /* cursor at screen pixel (40,12), button up: follower stays; screen layer maps to
                 * world (40+6, 36-12-5) = (46,19) -> pixel (46,17). */
                fb_win_scene_set_input(fx, 40.0, 12.0, 0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -205;
                }
                if (!red(10, 26) || !bg(40, 12) || !green(46, 17) || !bg(6, 5)) {
                    fb_win_scene_close(fx);
                    return -205;
                }
                /* left button down: follower jumps to cursorWorldPosition (40, 36-12) = (40,24)
                 * -> pixel (40,12); old spot clears; screen layer stays at pixel (46,17). */
                fb_win_scene_set_input(fx, 40.0, 12.0, 1);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -206;
                }
                if (!red(40, 12) || !bg(10, 26) || !green(46, 17)) {
                    fb_win_scene_close(fx);
                    return -206;
                }
                /* 2x output (128x72, cover=2): cursor screen (80,24) -> world (40,24), so the red
                 * layer is at output pixel (80,24); the screen layer sits at world (46,19) ->
                 * output pixel (92,34); the old spot world (10,10) -> pixel (20,52) is clear.
                 * (Also proves engine.screenResolution follows the view.) */
                {
                    const int W2 = 128, H2 = 72;
                    std::vector<uint8_t> img2((size_t)W2 * H2 * 4);
                    auto at2 = [&](int x, int y, int ch) { return (int)img2[((size_t)y * W2 + x) * 4 + ch]; };
                    fb_win_scene_set_input(fx, 80.0, 24.0, 1);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img2.data(), W2, H2) != 0) {
                        fb_win_scene_close(fx);
                        return -207;
                    }
                    if (!(at2(80, 24, 2) > 230 && at2(80, 24, 1) < 40 && at2(80, 24, 0) < 40) ||
                        !(at2(92, 34, 1) > 230 && at2(92, 34, 2) < 40 && at2(92, 34, 0) < 40) ||
                        !(at2(20, 52, 2) < 45 && at2(20, 52, 1) < 70 && at2(20, 52, 0) < 100)) {
                        fb_win_scene_close(fx);
                        return -207;
                    }
                }
                /* button released (cursor still at screen 40,12): follower returns to world (10,10)
                 * -> pixel (10,26); the screen layer stays at pixel (46,17). */
                fb_win_scene_set_input(fx, 40.0, 12.0, 0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -208;
                }
                if (!red(10, 26) || !green(46, 17) || !bg(40, 12)) {
                    fb_win_scene_close(fx);
                    return -208;
                }
                fb_win_scene_close(fx);
            } else {
                return -203;
            }
        }
        /* M3.3c SceneScript lifecycle: top-level module state, init(), applyUserProperties(props),
         * hasOwnProperty, persistent vars across calls and console.log. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-events";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -209;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                /* first update: frames = 100 + speed(2) = 102 -> color [1, 0.51, 0.2]: R255 G130 B51. */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -209;
                }
                const int r1 = at(20, 18, 2), g1 = at(20, 18, 1), b1 = at(20, 18, 0);
                if (r1 < 245 || g1 < 126 || g1 > 134 || b1 < 46 || b1 > 56) {
                    fb_win_scene_close(fx);
                    return -210;
                }
                /* second update uses the persisted `frames` (104) and `speed` (2): G ~133. */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -209;
                }
                const int g2 = at(20, 18, 1);
                if (g2 < g1 + 2 || g2 > g1 + 4) {
                    fb_win_scene_close(fx);
                    return -211;
                }
                /* third update: +2 again (106 -> G ~135). */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -209;
                }
                const int g3 = at(20, 18, 1);
                if (g3 < g2 + 2 || g3 > g2 + 4) {
                    fb_win_scene_close(fx);
                    return -212;
                }
                fb_win_scene_close(fx);
            } else {
                return -209;
            }
        }
        /* M3.3d SceneScript timers + closures: setTimeout/setInterval callbacks on the scene
         * clock, arrow expression/block bodies, function expressions, cancel handle. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-timer";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -213;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto check = [&](double t, int rlo, int rhi, int glo, int ghi, int code) -> int {
                    fb_win_scene_set_time(fx, t);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) return -213;
                    const int R = at(16, 18, 2), G = at(16, 18, 1), B = at(16, 18, 0);
                    if (R < rlo || R > rhi || G < glo || G > ghi || B < 48 || B > 54) return code;
                    return 0;
                };
                int rc = 0;
                /* t=0: init scheduled timers, none due yet: [0, 0, 0.2] -> (0, 0, 51). */
                if (rc == 0) rc = check(0.0, 0, 2, 0, 2, -214);
                /* t=0.06: 50 ms timeout (arrow expression) fired: acc=1 -> R~1. */
                if (rc == 0) rc = check(0.06, 0, 4, 0, 2, -215);
                /* t=0.26: 250 ms interval fired: acc=11, ticks=1 -> R~14, G~26. */
                if (rc == 0) rc = check(0.26, 12, 16, 23, 28, -216);
                /* t=0.51: interval (due 0.5) + 500 ms timeout (function expression): acc=121,
                 * ticks=2 -> R~154, G~51. */
                if (rc == 0) rc = check(0.51, 152, 157, 49, 53, -217);
                /* t=0.76: interval due 0.75: acc=131, ticks=3 -> R~167, G~76. */
                if (rc == 0) rc = check(0.76, 165, 169, 74, 79, -218);
                /* t=1.01: interval due 1.0: acc=141, ticks=4 -> R~180, G~102; B stays ~51
                 * (the cancelled 100 ms timeout never fired). */
                if (rc == 0) rc = check(1.01, 178, 182, 100, 104, -219);
                fb_win_scene_close(fx);
                if (rc != 0) return rc;
            } else {
                return -213;
            }
        }
        /* M3.3d SceneScript cursor events: cursorDown/cursorUp/cursorClick, hit-testing,
         * topmost layer selection, CursorEvent.localPosition, release-elsewhere semantics. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-cursor";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -220;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto shot = [&]() -> bool { return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) == 0; };
                fb_win_scene_set_time(fx, 0.0);
                /* default (no click): box [0,0,0] at (18,12) (world 18,24). */
                if (!shot() || at(18, 12, 2) > 3 || at(18, 12, 1) > 3 || at(18, 12, 0) > 3) {
                    fb_win_scene_close(fx);
                    return -221;
                }
                /* press at world (18,24) -> screen pixel (18,12): cursorDown fires (events=1,
                 * lastLocalX=2); next steady compose shows [1/200, 0, 2/8] -> R1 G0 B64. */
                fb_win_scene_set_input(fx, 18.0, 12.0, 1);
                if (!shot() || !shot() || at(18, 12, 2) > 4 || at(18, 12, 1) > 2 || at(18, 12, 0) < 61 ||
                    at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -222;
                }
                /* release on the box: cursorUp (+10) then cursorClick (+100, clicks=1) ->
                 * [111/200, 0.1, 0.25] = R142 G26 B64. */
                fb_win_scene_set_input(fx, 18.0, 12.0, 0);
                if (!shot() || !shot() || at(18, 12, 2) < 139 || at(18, 12, 2) > 145 || at(18, 12, 1) < 24 ||
                    at(18, 12, 1) > 28 || at(18, 12, 0) < 61 || at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -223;
                }
                /* press box, drag off (still down) and release elsewhere: cursorUp fires on the
                 * pressed box (+10), cursorClick does not: events=122, clicks=1 -> R156 G26 B64. */
                fb_win_scene_set_input(fx, 18.0, 12.0, 1);
                shot();
                fb_win_scene_set_input(fx, 8.0, 28.0, 1);
                shot();
                fb_win_scene_set_input(fx, 8.0, 28.0, 0);
                shot();
                if (!shot() || at(18, 12, 2) < 152 || at(18, 12, 2) > 159 || at(18, 12, 1) < 24 ||
                    at(18, 12, 1) > 28 || at(18, 12, 0) < 61 || at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -224;
                }
                /* click at world (22,24) -> screen pixel (22,12): cover is topmost, its
                 * cursorClick hits=1 -> cover [0, 0.1, 0] = R0 G26 B0. */
                fb_win_scene_set_input(fx, 22.0, 12.0, 1);
                shot();
                fb_win_scene_set_input(fx, 22.0, 12.0, 0);
                shot();
                if (!shot() || at(22, 12, 2) > 3 || at(22, 12, 1) < 24 || at(22, 12, 1) > 28 ||
                    at(22, 12, 0) > 3) {
                    fb_win_scene_close(fx);
                    return -225;
                }
                /* the covered box received no cursorDown/cursorClick from the cover click:
                 * still [122/200, 0.1, 0.25] = R156 G26 B64 at (18,12). */
                if (at(18, 12, 2) < 152 || at(18, 12, 2) > 159 || at(18, 12, 1) < 24 || at(18, 12, 1) > 28 ||
                    at(18, 12, 0) < 61 || at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -226;
                }
                /* M3.3e hover/drag events on the `hover` layer (world 52,28 -> pixel 52,8):
                 * enter=1, leave=0, moves=1 -> [0.1, 0, 0.05] => R~25 G0 B~13. */
                fb_win_scene_set_input(fx, 52.0, 8.0, 0);
                if (!shot() || !shot() || at(52, 8, 2) < 23 || at(52, 8, 2) > 28 || at(52, 8, 1) > 2 ||
                    at(52, 8, 0) < 10 || at(52, 8, 0) > 16) {
                    fb_win_scene_close(fx);
                    return -227;
                }
                /* move inside the hover layer: moves=2 -> B = 0.1 ~ 25 (R still ~25, G 0). */
                fb_win_scene_set_input(fx, 54.0, 8.0, 0);
                if (!shot() || !shot() || at(52, 8, 2) < 23 || at(52, 8, 2) > 28 || at(52, 8, 1) > 2 ||
                    at(52, 8, 0) < 23 || at(52, 8, 0) > 28) {
                    fb_win_scene_close(fx);
                    return -228;
                }
                /* leave to empty space (2,34): leave=1 -> [0.1, 0.1, 0.1] => R/G/B ~25. */
                fb_win_scene_set_input(fx, 2.0, 34.0, 0);
                if (!shot() || !shot() || at(52, 8, 2) < 23 || at(52, 8, 2) > 28 || at(52, 8, 1) < 23 ||
                    at(52, 8, 1) > 28 || at(52, 8, 0) < 23 || at(52, 8, 0) > 28) {
                    fb_win_scene_close(fx);
                    return -229;
                }
                /* press on the hover layer: enters again (enter=2), no cursorMove on press:
                 * [0.2, 0.1, 0.1] => R~51 G~25 B~25. */
                fb_win_scene_set_input(fx, 52.0, 8.0, 1);
                if (!shot() || !shot() || at(52, 8, 2) < 48 || at(52, 8, 2) > 54 || at(52, 8, 1) < 23 ||
                    at(52, 8, 1) > 28 || at(52, 8, 0) < 23 || at(52, 8, 0) > 28) {
                    fb_win_scene_close(fx);
                    return -230;
                }
                /* drag outside the layer while held: captured layer still gets cursorMove
                 * (moves=3) -> B = 0.15 ~ 38; R~51 G~25. */
                fb_win_scene_set_input(fx, 60.0, 8.0, 1);
                if (!shot() || !shot() || at(52, 8, 2) < 48 || at(52, 8, 2) > 54 || at(52, 8, 1) < 23 ||
                    at(52, 8, 1) > 28 || at(52, 8, 0) < 36 || at(52, 8, 0) > 41) {
                    fb_win_scene_close(fx);
                    return -231;
                }
                /* drag across the box while held: cursorMove only to the captured hover layer
                 * (moves=4 -> [0.2, 0.1, 0.2]); the box receives no enter/down/move. */
                fb_win_scene_set_input(fx, 18.0, 12.0, 1);
                if (!shot() || !shot() || at(52, 8, 2) < 48 || at(52, 8, 2) > 54 || at(52, 8, 1) < 23 ||
                    at(52, 8, 1) > 28 || at(52, 8, 0) < 48 || at(52, 8, 0) > 54 || at(18, 12, 2) < 152 ||
                    at(18, 12, 2) > 159 || at(18, 12, 1) < 24 || at(18, 12, 1) > 28 || at(18, 12, 0) < 61 ||
                    at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -232;
                }
                /* release over the box: no click on the hover layer (outside), then hover leaves
                 * the hover layer (leave=2) and enters the box: [0.2, 0.2, 0.2] => R/G/B ~51. */
                fb_win_scene_set_input(fx, 18.0, 12.0, 0);
                if (!shot() || !shot() || at(52, 8, 2) < 48 || at(52, 8, 2) > 54 || at(52, 8, 1) < 48 ||
                    at(52, 8, 1) > 54 || at(52, 8, 0) < 48 || at(52, 8, 0) > 54) {
                    fb_win_scene_close(fx);
                    return -233;
                }
                /* the box received no click when released: still [122/200, 0.1, 0.25] R156 G26 B64. */
                if (at(18, 12, 2) < 152 || at(18, 12, 2) > 159 || at(18, 12, 1) < 24 || at(18, 12, 1) > 28 ||
                    at(18, 12, 0) < 61 || at(18, 12, 0) > 67) {
                    fb_win_scene_close(fx);
                    return -234;
                }
                fb_win_scene_close(fx);
            } else {
                return -220;
            }
        }
        /* M3.3f SceneScript shared object + localStorage (get/set/delete/clear, screens/global
         * locations, persisted JSON file, survives reopen while `shared` resets each open). */
        {
            const std::string sdir =
                (std::filesystem::temp_directory_path() / "frame-blood-selftest-storage").generic_string();
            std::error_code sec;
            std::filesystem::remove_all(sdir, sec);
            fb_win_scene_set_storage_dir(sdir.c_str());
            const int W = 64, H = 36;
            std::vector<uint8_t> img((size_t)W * H * 4);
            auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
            auto open_storage = [&]() -> FbScene * {
                FbScene *fx = nullptr;
                const char *dir = "tests/fixtures/we-storage";
                char diag[1024];
                diag[0] = '\0';
                if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) != 0 || !fx)
                    return nullptr;
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return nullptr;
                }
                return fx;
            };
            int rc = 0;
            FbScene *fx = open_storage();
            if (!fx) {
                rc = -235;
            } else {
                fb_win_scene_set_time(fx, 0.0);
                /* fresh storage: count=0, shared empty, tool=8 -> writer (16,18) [0,0,0.28]=(0,0,71);
                 * reader (40,18) reads shared after writer init: [1,0,0.22]=(255,0,56). */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    rc = -235;
                } else if (at(16, 18, 2) > 2 || at(16, 18, 1) > 2 || at(16, 18, 0) < 68 || at(16, 18, 0) > 74 ||
                           at(40, 18, 2) < 250 || at(40, 18, 1) > 2 || at(40, 18, 0) < 53 || at(40, 18, 0) > 59) {
                    rc = -236;
                }
                /* click writer: count=1 persisted, shared.clicks=1 seen by both layers ->
                 * writer [0.1, 0.1, 0.28]=(26,26,71), reader [1, 0.1, 0.22]=(255,26,56). */
                if (rc == 0) {
                    fb_win_scene_set_input(fx, 16.0, 18.0, 1);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) rc = -235;
                    fb_win_scene_set_input(fx, 16.0, 18.0, 0);
                    if (rc == 0 && (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 ||
                                    fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0))
                        rc = -235;
                    if (rc == 0 && (at(16, 18, 2) < 23 || at(16, 18, 2) > 28 || at(16, 18, 1) < 23 ||
                                    at(16, 18, 1) > 28 || at(16, 18, 0) < 68 || at(16, 18, 0) > 74 ||
                                    at(40, 18, 2) < 250 || at(40, 18, 1) < 23 || at(40, 18, 1) > 28 ||
                                    at(40, 18, 0) < 53 || at(40, 18, 0) > 59))
                        rc = -237;
                }
                fb_win_scene_close(fx);
            }
            /* reopen: count=1 loaded from the persisted file; shared.clicks is reset (0):
             * writer [0.1, 0, 0.28]=(26,0,71), reader [1, 0, 0.22]=(255,0,56). */
            if (rc == 0) {
                fx = open_storage();
                if (!fx) {
                    rc = -235;
                } else {
                    fb_win_scene_set_time(fx, 0.0);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                        rc = -235;
                    } else if (at(16, 18, 2) < 23 || at(16, 18, 2) > 28 || at(16, 18, 1) > 2 ||
                               at(16, 18, 0) < 68 || at(16, 18, 0) > 74 || at(40, 18, 2) < 250 ||
                               at(40, 18, 1) > 2 || at(40, 18, 0) < 53 || at(40, 18, 0) > 59) {
                        rc = -238;
                    }
                    fb_win_scene_close(fx);
                }
            }
            /* after clearing the storage directory a third open starts from count=0 again. */
            if (rc == 0) {
                std::filesystem::remove_all(sdir, sec);
                fx = open_storage();
                if (!fx) {
                    rc = -235;
                } else {
                    fb_win_scene_set_time(fx, 0.0);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                        rc = -235;
                    } else if (at(16, 18, 2) > 2 || at(16, 18, 1) > 2 || at(16, 18, 0) < 68 ||
                               at(16, 18, 0) > 74 || at(40, 18, 2) < 250 || at(40, 18, 1) > 2 ||
                               at(40, 18, 0) < 53 || at(40, 18, 0) > 59) {
                        rc = -239;
                    }
                    fb_win_scene_close(fx);
                }
            }
            std::filesystem::remove_all(sdir, sec);
            fb_win_scene_set_storage_dir(nullptr);
            if (rc != 0) return rc;
        }
        /* M3.3g SceneScript ES modules: import * as X from 'WEMath'/'WEColor'/'WEVector',
         * module functions/constants + top-level `export let __workshopId`. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-modules";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -240;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -240;
                }
                /* math @ (10,18): smoothStep=0.15625 (40), mix=0.35 (89), deg/rad constants 0.6 (153). */
                if (at(10, 18, 2) < 37 || at(10, 18, 2) > 43 || at(10, 18, 1) < 86 || at(10, 18, 1) > 92 ||
                    at(10, 18, 0) < 150 || at(10, 18, 0) > 156) {
                    fb_win_scene_close(fx);
                    return -241;
                }
                /* color @ (30,18): normalizeColor+rgb2hsv+hsv2rgb round trip [1,0.4,0] -> (255,102,51). */
                if (at(30, 18, 2) < 250 || at(30, 18, 1) < 99 || at(30, 18, 1) > 105 || at(30, 18, 0) < 48 ||
                    at(30, 18, 0) > 54) {
                    fb_win_scene_close(fx);
                    return -242;
                }
                /* wrap @ (50,18): hsv2rgb negative hue wrap + expandColor -> (51,204,138). */
                if (at(50, 18, 2) < 48 || at(50, 18, 2) > 54 || at(50, 18, 1) < 201 || at(50, 18, 1) > 207 ||
                    at(50, 18, 0) < 135 || at(50, 18, 0) > 141) {
                    fb_win_scene_close(fx);
                    return -243;
                }
                /* vec @ (40,22) [world (40,14)]: angleVector2(60)/vectorAngle2 -> (64,110,51). */
                if (at(40, 22, 2) < 61 || at(40, 22, 2) > 67 || at(40, 22, 1) < 107 || at(40, 22, 1) > 113 ||
                    at(40, 22, 0) < 48 || at(40, 22, 0) > 54) {
                    fb_win_scene_close(fx);
                    return -244;
                }
                fb_win_scene_close(fx);
            } else {
                return -240;
            }
        }
        /* M3.4a clean-room custom GLSL-subset post-effect shaders (translated to HLSL on GPU,
         * interpreted by the CPU reference evaluator for the CPU compositor). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-glslfx";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fprintf(stderr, "we-glslfx diag: %s\n", diag);
                    fb_win_scene_close(fx);
                    return -245;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -245;
                }
                /* one @ (16,18): mix/luma/u_Tint/u_Amount -> ~(146,155,111). */
                if (at(16, 18, 2) < 142 || at(16, 18, 2) > 150 || at(16, 18, 1) < 151 || at(16, 18, 1) > 159 ||
                    at(16, 18, 0) < 107 || at(16, 18, 0) > 115) {
                    fb_win_scene_close(fx);
                    return -246;
                }
                /* two @ (44,18): vec2/length/clamp/if + u_Strength vignette -> ~(104,58,23). */
                if (at(44, 18, 2) < 100 || at(44, 18, 2) > 108 || at(44, 18, 1) < 54 || at(44, 18, 1) > 62 ||
                    at(44, 18, 0) < 19 || at(44, 18, 0) > 28) {
                    fb_win_scene_close(fx);
                    return -247;
                }
                /* background outside both layers stays clear (0.1,0.2,0.3) = (25,51,76). */
                if (at(30, 18, 2) < 21 || at(30, 18, 2) > 29 || at(30, 18, 1) < 47 || at(30, 18, 1) > 55 ||
                    at(30, 18, 0) < 72 || at(30, 18, 0) > 80) {
                    fb_win_scene_close(fx);
                    return -248;
                }
                fb_win_scene_close(fx);
            } else {
                return -245;
            }
        }
        /* M3.4b custom shader uniforms animated by a timeline and a SceneScript binding. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderanim";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -249;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 || !near3(16, 18, 89, 115, 57, 5)) {
                    fb_win_scene_close(fx);
                    return -250;
                }
                fb_win_scene_set_time(fx, 0.5);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 || !near3(16, 18, 127, 132, 96, 5)) {
                    fb_win_scene_close(fx);
                    return -251;
                }
                fb_win_scene_set_time(fx, 1.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 || !near3(16, 18, 162, 162, 162, 5)) {
                    fb_win_scene_close(fx);
                    return -252;
                }
                fb_win_scene_close(fx);
            } else {
                return -249;
            }
        }
        /* M3.4c multi-pass custom shader chain + extra sampler texture (mask). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderchain";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -253;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -253;
                }
                /* pass0 gain 1.5 clamps c to (1,0.6,0.3); pass1 mixes with bilinear mask at
                 * uv (0.5078,0.5139) ~ (0.501,0.516,0.256) by 0.5 -> ~(191,142,71). */
                if (std::abs(at(32, 18, 2) - 191) > 6 || std::abs(at(32, 18, 1) - 142) > 6 ||
                    std::abs(at(32, 18, 0) - 71) > 6) {
                    fb_win_scene_close(fx);
                    return -254;
                }
                /* transparent background outside the layer stays clear (25,51,76): shader RGB at
                 * alpha 0 must not leak into the canvas. */
                if (at(10, 10, 2) < 21 || at(10, 10, 2) > 29 || at(10, 10, 1) < 47 || at(10, 10, 1) > 55 ||
                    at(10, 10, 0) < 72 || at(10, 10, 0) > 80) {
                    fb_win_scene_close(fx);
                    return -255;
                }
                fb_win_scene_close(fx);
            } else {
                return -253;
            }
        }
        /* M3.3h SceneScript plain objects, new Vec2/3/4, object literals and member writes. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-objects";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -256;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -256;
                }
                /* lit @ (10,18): object literal + new Vec3 + Vec4() + member writes -> (102,115,26). */
                if (!near3(10, 18, 102, 115, 26, 4)) {
                    fb_win_scene_close(fx);
                    return -257;
                }
                /* matvec @ (30,18): WEColor with Vec3/object args, returns new Vec3 -> (51,204,102). */
                if (!near3(30, 18, 51, 204, 102, 4)) {
                    fb_win_scene_close(fx);
                    return -258;
                }
                /* sharedobj @ (50,18): first update count=1 -> [0.5,0.5,0.1] = (128,128,26). */
                if (!near3(50, 18, 128, 128, 26, 4)) {
                    fb_win_scene_close(fx);
                    return -259;
                }
                /* second compose: object reference mutation 2+3=5 and persisted count=2 -> (128,128,51). */
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0 || !near3(50, 18, 128, 128, 51, 4)) {
                    fb_win_scene_close(fx);
                    return -260;
                }
                fb_win_scene_close(fx);
            } else {
                return -256;
            }
        }
        /* M3.4d MP4 video texture: Media Foundation frames selected by the scene clock. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-video";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -261;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto frame_at = [&](double t, int R, int G, int B, int code) -> int {
                    fb_win_scene_set_time(fx, t);
                    if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) return -261;
                    /* pixel (32,18): world (32,18) inside the 16x16 layer; tolerance for H.264. */
                    if (std::abs(at(32, 18, 2) - R) > 12 || std::abs(at(32, 18, 1) - G) > 12 ||
                        std::abs(at(32, 18, 0) - B) > 12)
                        return code;
                    return 0;
                };
                int rc = 0;
                /* frames at 100 ms: 0-2 red, 3-5 green, 6-8 blue, 9-11 yellow; 1200 ms loop. */
                if (rc == 0) rc = frame_at(0.05, 255, 0, 2, -262);
                if (rc == 0) rc = frame_at(0.35, 2, 254, 3, -263);
                if (rc == 0) rc = frame_at(0.65, 0, 0, 255, -264);
                if (rc == 0) rc = frame_at(0.95, 255, 254, 5, -265);
                if (rc == 0) rc = frame_at(1.25, 255, 0, 2, -266); /* wraps to frame 0 (red) */
                fb_win_scene_close(fx);
                if (rc != 0) return rc;
            } else {
                return -261;
            }
        }
        /* M3.3i SceneScript engine.animate tweens (alpha / origin, easing, callbacks, cancel). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-animate";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -267;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                auto compose = [&](double t) -> bool {
                    fb_win_scene_set_time(fx, t);
                    return fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) == 0;
                };
                /* t=0: fade alpha 0 -> clear bg at (12,18); slide at (40,26); blink still opaque
                 * after stop(); flag G = (cancelled=1)*0.6 -> (0,153,51). */
                if (!compose(0.0) || !near3(12, 18, 25, 51, 76, 5) || !near3(40, 26, 51, 204, 76, 5) ||
                    !near3(12, 8, 230, 51, 51, 5) || !near3(56, 6, 0, 153, 51, 5)) {
                    fb_win_scene_close(fx);
                    return -268;
                }
                /* t=0.25: EASE_IN_OUT p=0.25 -> e=0.125 -> slide x=42 at pixel (42,26);
                 * pixel (37,26) left of the 39..45 span stays clear. */
                if (!compose(0.25) || !near3(42, 26, 51, 204, 76, 5) || !near3(37, 26, 25, 51, 76, 5)) {
                    fb_win_scene_close(fx);
                    return -269;
                }
                /* t=0.5: fade alpha 0.5 -> 0.45,0.4,0.35 = (115,102,89); slide x=48. */
                if (!compose(0.5) || !near3(12, 18, 115, 102, 89, 5) || !near3(48, 26, 51, 204, 76, 5)) {
                    fb_win_scene_close(fx);
                    return -270;
                }
                /* t=1.0: fade alpha 1 -> (204,153,102); slide x=56; old x=48 clear. */
                if (!compose(1.0) || !near3(12, 18, 204, 153, 102, 5) || !near3(56, 26, 51, 204, 76, 5) ||
                    !near3(48, 26, 25, 51, 76, 5)) {
                    fb_win_scene_close(fx);
                    return -271;
                }
                /* onComplete fired at t=1 -> flag (255,153,51); blink remains opaque (230,51,51). */
                if (!near3(56, 6, 255, 153, 51, 5) || !near3(12, 8, 230, 51, 51, 5)) {
                    fb_win_scene_close(fx);
                    return -272;
                }
                fb_win_scene_close(fx);
            } else {
                return -267;
            }
        }
        /* M3.3j SceneScript ES library: array methods, string methods, JSON round trips. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-es";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr ||
                    !fb_win_scene_is_animated(fx)) {
                    fb_win_scene_close(fx);
                    return -273;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -273;
                }
                /* arrays @ (10,18): push/pop/map/filter/forEach/reverse/indexOf/join/slice -> (136,128,128). */
                if (!near3(10, 18, 136, 128, 128, 5)) {
                    fb_win_scene_close(fx);
                    return -274;
                }
                /* strings @ (30,18): split/case/substring/indexOf/replace/startsWith/endsWith/trim -> (128,204,76). */
                if (!near3(30, 18, 128, 204, 76, 5)) {
                    fb_win_scene_close(fx);
                    return -275;
                }
                /* json @ (50,18): JSON.stringify/parse/stringify round trip of an object -> (102,153,51). */
                if (!near3(50, 18, 102, 153, 51, 5)) {
                    fb_win_scene_close(fx);
                    return -276;
                }
                fb_win_scene_close(fx);
            } else {
                return -273;
            }
        }
        /* M3.4e GLSL-subset loops + local arrays + scalar casts in a custom shader pass. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderloop";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -277;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -277;
                }
                /* center pixel (32,18): 3 in-bounds taps with weights 0.25/0.5/0.25 -> (204,102,51). */
                if (!near3(32, 18, 204, 102, 51, 5)) {
                    fb_win_scene_close(fx);
                    return -278;
                }
                /* right-edge pixel (35,18): +spread tap leaves the layer -> 0.75 * c = (153,76,38). */
                if (!near3(35, 18, 153, 76, 38, 6)) {
                    fb_win_scene_close(fx);
                    return -279;
                }
                /* background outside the layer stays clear. */
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -280;
                }
                fb_win_scene_close(fx);
            } else {
                return -277;
            }
        }
        /* M3.4f shader control flow: discard, while, break/continue and gl_FragCoord. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderflow";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -281;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -281;
                }
                /* (48,18): kept, while loop with continue/break yields k=0.75 -> (153,76,38). */
                if (!near3(48, 18, 153, 76, 38, 5)) {
                    fb_win_scene_close(fx);
                    return -282;
                }
                /* (16,18): gl_FragCoord.x=16.5 < 32 -> discard -> background clear. */
                if (!near3(16, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -283;
                }
                /* boundary: pixel 31 (centre 31.5) discarded, pixel 32 (centre 32.5) kept. */
                if (!near3(31, 18, 25, 51, 76, 4) || !near3(32, 18, 153, 76, 38, 5)) {
                    fb_win_scene_close(fx);
                    return -284;
                }
                fb_win_scene_close(fx);
            } else {
                return -281;
            }
        }
        /* M3.4g uniform arrays + math builtins (atan/mod/normalize/distance/reflect/...). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderlib";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -285;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -285;
                }
                /* weighted kernel sum 0.1+0.4+0.9=1.4 times math factor 1.0 on (0.4,0.3,0.2) -> (143,107,71). */
                if (!near3(32, 18, 143, 107, 71, 5)) {
                    fb_win_scene_close(fx);
                    return -286;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -287;
                }
                fb_win_scene_close(fx);
            } else {
                return -285;
            }
        }
        /* M3.4h mat2 matrix type: constructors, mat*vec, vec*mat, mat*mat, column index. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shadermat";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -288;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -288;
                }
                /* factor 4.5 * (0.1,0.05,0.025) -> (115,57,29) on layer; outside background. */
                if (!near3(32, 18, 115, 57, 29, 5)) {
                    fb_win_scene_close(fx);
                    return -289;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -290;
                }
                fb_win_scene_close(fx);
            } else {
                return -288;
            }
        }
        /* M3.4i mat3/mat4 types + matrix uniforms (cbuffer rows). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderxform";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -291;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -291;
                }
                /* mat3/mat4 ops + matrix uniforms -> factor 6.7 * (0.1125,0.05,0.025) = (192,85,43). */
                if (!near3(34, 20, 192, 85, 43, 6)) {
                    fb_win_scene_close(fx);
                    return -292;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -293;
                }
                fb_win_scene_close(fx);
            } else {
                return -291;
            }
        }
        /* M3.4j user-defined functions in custom shaders. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderfunc";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -294;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -294;
                }
                /* luma/tint/rot2/accum helper functions -> (0.1,0.1,0.05) * 2.5992504 = (66,66,33). */
                if (!near3(34, 20, 66, 66, 33, 4)) {
                    fb_win_scene_close(fx);
                    return -295;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -296;
                }
                fb_win_scene_close(fx);
            } else {
                return -294;
            }
        }
        /* M3.4k #define macros + file-scope const declarations in custom shaders. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderglobal";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -297;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -297;
                }
                /* macros + consts + helper reading a global const -> (0.1,0.1,0.05) * 3.18 = (81,81,41). */
                if (!near3(34, 20, 81, 81, 41, 5)) {
                    fb_win_scene_close(fx);
                    return -298;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -299;
                }
                fb_win_scene_close(fx);
            } else {
                return -297;
            }
        }
        /* M3.4l vertex-stage custom shader (gl_Position/varying transform). */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shadervert";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -300;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -300;
                }
                /* VS moves the quad to px x 32..63, py 14..31 and maps source uv -> the layer
                 * (centered at world 32,18: source px 28..35, py 14..21) onto px 44..51, py 19..26:
                 * (48,23) = (0.1,0.1,0.05)*2 = (51,51,26). */
                if (!near3(48, 23, 51, 51, 26, 4)) {
                    fb_win_scene_close(fx);
                    return -301;
                }
                /* inside the quad but outside the sampled layer, and outside the transformed quad. */
                if (!near3(40, 20, 25, 51, 76, 4) || !near3(16, 18, 25, 51, 76, 4) ||
                    !near3(52, 10, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -302;
                }
                fb_win_scene_close(fx);
            } else {
                return -300;
            }
        }
        /* M3.4m preprocessor conditionals (#if/#ifdef/#ifndef/#elif/#else/#endif) + function-like macros. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shadercond";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -303;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -303;
                }
                /* GAIN(0.5)+ADD(0.5,1.25)+extra()+u_Amount = 1+1.75+0.25+0.25 = 3.25 on the layer. */
                if (!near3(32, 18, 83, 83, 41, 5)) {
                    fb_win_scene_close(fx);
                    return -304;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -305;
                }
                fb_win_scene_close(fx);
            } else {
                return -303;
            }
        }
        /* M3.4n structs: declarations, nested fields, constructors, member ops, struct-returning helper. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-shaderstruct";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "ignored") != nullptr || strstr(diag, "unsupported") != nullptr) {
                    fb_win_scene_close(fx);
                    return -306;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -306;
                }
                /* nested struct ctor + member += / multiply / assignment -> (0.1,0.1,0.05) * 2.1875 = (56,56,28). */
                if (!near3(32, 18, 56, 56, 28, 4)) {
                    fb_win_scene_close(fx);
                    return -307;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -308;
                }
                fb_win_scene_close(fx);
            } else {
                return -306;
            }
        }
        /* M3.3k SceneScript: project JS modules (import/export) + scene-global scripts sharing shared. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-scriptmod";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "module '") != nullptr || strstr(diag, "script ignored") != nullptr) {
                    fb_win_scene_close(fx);
                    return -309;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -309;
                }
                /* module half()/factor() + scene script shared -> layer color (0.3, 0.3, 0.1). */
                if (!near3(32, 18, 77, 77, 26, 5)) {
                    fb_win_scene_close(fx);
                    return -310;
                }
                if (!near3(20, 18, 25, 51, 76, 4)) {
                    fb_win_scene_close(fx);
                    return -311;
                }
                fb_win_scene_close(fx);
            } else {
                return -309;
            }
        }
        /* M3.5a 3D model layer: OBJ cube + texture + TRS + perspective projection + flat directional light. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-model3d";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "skipped") != nullptr || strstr(diag, "not found") != nullptr) {
                    fb_win_scene_close(fx);
                    return -312;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -312;
                }
                /* flat-shaded cube: top face (36,14) brightest, side faces mid, lower faces dark. */
                if (!near3(32, 18, 108, 108, 108, 5) || !near3(36, 14, 172, 172, 172, 6) ||
                    !near3(28, 14, 120, 120, 120, 6) || !near3(28, 22, 48, 48, 48, 6)) {
                    fb_win_scene_close(fx);
                    return -313;
                }
                if (!near3(6, 6, 26, 51, 77, 4)) {
                    fb_win_scene_close(fx);
                    return -314;
                }
                fb_win_scene_close(fx);
            } else {
                return -312;
            }
        }
        /* M3.5b multi-part 3D model + per-vertex vn smooth normals + material JSON texture. */
        {
            FbScene *fx = nullptr;
            const char *dir = "tests/fixtures/we-model3d2";
            char diag[1024];
            diag[0] = '\0';
            if (fb_win_scene_open((const uint8_t *)dir, strlen(dir), &fx, diag, sizeof(diag)) == 0 && fx) {
                if (strstr(diag, "skipped") != nullptr || strstr(diag, "not found") != nullptr) {
                    fb_win_scene_close(fx);
                    return -315;
                }
                const int W = 64, H = 36;
                std::vector<uint8_t> img((size_t)W * H * 4);
                auto at = [&](int x, int y, int ch) { return (int)img[((size_t)y * W + x) * 4 + ch]; };
                auto near3 = [&](int x, int y, int R, int G, int B, int tol) {
                    return std::abs(at(x, y, 2) - R) <= tol && std::abs(at(x, y, 1) - G) <= tol &&
                           std::abs(at(x, y, 0) - B) <= tol;
                };
                fb_win_scene_set_time(fx, 0.0);
                if (fb_win_scene_compose(fx, 0.0, 0.0, img.data(), W, H) != 0) {
                    fb_win_scene_close(fx);
                    return -315;
                }
                /* octahedron (material gray.tex 160, smooth vn shading): gradient across the faces. */
                if (!near3(32, 18, 87, 87, 87, 4) || !near3(32, 15, 108, 108, 108, 5) ||
                    !near3(32, 21, 60, 60, 60, 5) || !near3(29, 18, 72, 72, 72, 5) ||
                    !near3(35, 18, 98, 98, 98, 5)) {
                    fb_win_scene_close(fx);
                    return -316;
                }
                /* second part: white cube tinted (1, 0.8, 0.6) at part origin [4.2,0,0]. */
                if (!near3(56, 15, 64, 51, 38, 5) || !near3(54, 13, 156, 125, 93, 6)) {
                    fb_win_scene_close(fx);
                    return -316;
                }
                if (!near3(6, 6, 26, 51, 77, 4)) {
                    fb_win_scene_close(fx);
                    return -317;
                }
                fb_win_scene_close(fx);
            } else {
                return -315;
            }
        }
        return 0;
    }
    return 0;
}

/* ---- M3.1a Direct3D 11 GPU scene renderer ----------------------------------------
 * Quads are projected on the CPU with the same double-precision transforms/cover-fit as
 * fb_win_scene_compose and handed to the VS in NDC (x right, y up: NDC y=+1 is screen top).
 * Textures are uploaded premultiplied so linear/point sampling matches the CPU's
 * premultiplied bilinear weights; the PS multiplies by the premultiplied tint
 * (color * alpha) and blends with ONE / INV_SRC_ALPHA (Add) into the caller's RTV. */
struct FbGpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11PixelShader *ps_blur = nullptr; /* M3.2d separable box blur (one direction per pass) */
    ID3D11PixelShader *ps_pixelate = nullptr; /* M3.2z pixelate block snap pass */
    ID3D11PixelShader *ps_chroma = nullptr;   /* M3.3a radial RGB channel split pass */
    ID3D11InputLayout *layout = nullptr;
    ID3D11BlendState *blend = nullptr;
    ID3D11BlendState *blend_add = nullptr; /* additive particle blending (ONE, ONE) */
    ID3D11BlendState *blend_none = nullptr; /* blur passes write their result directly */
    ID3D11Buffer *cb_blur = nullptr;        /* float2 dir; int radius; float pad */
    ID3D11Buffer *cb_color = nullptr;       /* M3.2t 3x4 color transform rows (64 bytes) */
    ID3D11Buffer *cb_shader = nullptr;      /* M3.4a custom shader uniforms (16 float4 slots = 256 bytes) */
    ID3D11Buffer *cb_shader_vs = nullptr;   /* M3.4l custom vertex shader uniforms (16 float4 slots) */
    std::map<const ShaderFx *, ID3D11PixelShader *> custom_ps; /* M3.4a compiled custom shaders */
    std::map<const ShaderFx *, ID3D11VertexShader *> custom_vs; /* M3.4l compiled custom vertex shaders */
    /* Lazily created full-size ping-pong targets for blur layers (recreated on size change). */
    ID3D11Texture2D *blur_a = nullptr, *blur_b = nullptr;
    ID3D11RenderTargetView *blur_rtv_a = nullptr, *blur_rtv_b = nullptr;
    ID3D11ShaderResourceView *blur_srv_a = nullptr, *blur_srv_b = nullptr;
    int blur_w = 0, blur_h = 0;
    ID3D11RasterizerState *raster = nullptr;
    ID3D11SamplerState *sampler_linear = nullptr;
    ID3D11SamplerState *sampler_point = nullptr;
    ID3D11SamplerState *sampler_linear_wrap = nullptr; /* scroll effects repeat instead of clamping */
    ID3D11SamplerState *sampler_point_wrap = nullptr;
    ID3D11ShaderResourceView *white_srv = nullptr;
    ID3D11Buffer *vb = nullptr;
    UINT vb_verts = 0;
    std::map<std::pair<const Texture *, int>, ID3D11ShaderResourceView *> srvs;
    std::map<std::pair<const Texture *, int>, ID3D11Texture2D *> srv_tex; /* M3.4d video textures */
    std::map<const Texture *, uint64_t> video_uploaded;                  /* last uploaded frame id */
    bool prepared = false;
};

namespace {

struct FbGpuVertex {
    float x, y;
    float u, v;
    float r, g, b, a;
};

const char kFbGpuVS[] =
    "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "VSOut main(VSIn i) { VSOut o; o.pos = float4(i.pos, 0.0, 1.0); o.uv = i.uv; o.col = i.col; return o; }\n";

const char kFbGpuPS[] =
    "cbuffer ColorParams : register(b1) { float4 row0; float4 row1; float4 row2; float4 cpad; };\n"
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float4 o = tex0.Sample(smp0, i.uv) * i.col;\n"
    "    float3 rgb = o.a > 1e-6 ? o.rgb / o.a : float3(0.0, 0.0, 0.0);\n"
    "    rgb = float3(dot(row0, float4(rgb, 1.0)), dot(row1, float4(rgb, 1.0)), dot(row2, float4(rgb, 1.0)));\n"
    "    float vib = cpad.x;\n"
    "    if (abs(vib) > 1e-6) {\n"
    "        float l = dot(rgb, float3(0.299, 0.587, 0.114));\n"
    "        float mx = max(rgb.r, max(rgb.g, rgb.b));\n"
    "        float mn = min(rgb.r, min(rgb.g, rgb.b));\n"
    "        float k = vib >= 0.0 ? 1.0 + vib * (1.0 - (mx - mn)) : 1.0 + vib;\n"
    "        rgb = l + (rgb - l) * k;\n"
    "    }\n"
    "    rgb = saturate(rgb);\n"
    "    float plevels = cpad.y;\n"
    "    if (plevels >= 2.0) {\n"
    "        float pn = plevels - 1.0;\n"
    "        rgb = saturate(floor(rgb * pn + 0.5) / pn);\n"
    "    }\n"
    "    if (cpad.w > 1.5) {\n"
    "        float tl = dot(rgb, float3(0.299, 0.587, 0.114));\n"
    "        if (tl < cpad.z) rgb = float3(0.0, 0.0, 0.0);\n"
    "    } else if (cpad.w > 0.5) {\n"
    "        float tl = dot(rgb, float3(0.299, 0.587, 0.114));\n"
    "        rgb = tl >= cpad.z ? float3(1.0, 1.0, 1.0) : float3(0.0, 0.0, 0.0);\n"
    "    }\n"
    "    return float4(rgb * o.a, o.a);\n"
    "}\n";

/* M3.2d GPU blur: exact box blur along `dir` with `radius` texels each side (clamped UVs).
 * Matches fb_box_blur_h/v's clamped running sum; the shader max radius is 64. */
const char kFbGpuBlurPS[] =
    "cbuffer BlurParams : register(b0) { float2 dir; int radius; float pad; };\n"
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    int r = radius;\n"
    "    float4 sum = float4(0.0, 0.0, 0.0, 0.0);\n"
    "    for (int k = -64; k <= 64; k++) {\n"
    "        if (k >= -r && k <= r) sum += tex0.Sample(smp0, i.uv + dir * (float)k);\n"
    "    }\n"
    "    return sum / (float)(2 * r + 1);\n"
    "}\n";

/* M3.2z pixelate: each output pixel samples the centre texel of its (block.x x block.y) cell. */
const char kFbGpuPixelatePS[] =
    "cbuffer PixelParams : register(b0) { float2 block; int pad0; float pad1; };\n"
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    uint tw, th; tex0.GetDimensions(tw, th);\n"
    "    int2 sz = int2((int)tw, (int)th);\n"
    "    int2 bs = int2((int)block.x, (int)block.y);\n"
    "    int2 p = int2(floor(i.uv * float2((float)tw, (float)th)));\n"
    "    int2 c = (p / bs) * bs + bs / 2;\n"
    "    c = clamp(c, int2(0, 0), sz - int2(1, 1));\n"
    "    return tex0.Sample(smp0, (float2(c) + 0.5) / float2((float)tw, (float)th));\n"
    "}\n";

/* M3.3a chromatic aberration: radial R/B shift around uv (0.5,0.5), bilinear clamp sampling. */
const char kFbGpuChromaPS[] =
    "cbuffer ChromaParams : register(b0) { float strength; float pad1; float pad2; float pad3; };\n"
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float2 d = i.uv - float2(0.5, 0.5);\n"
    "    float4 g = tex0.Sample(smp0, i.uv);\n"
    "    float4 r = tex0.Sample(smp0, i.uv + d * strength);\n"
    "    float4 b = tex0.Sample(smp0, i.uv - d * strength);\n"
    "    return float4(r.r, g.g, b.b, max(r.a, max(g.a, b.a)));\n"
    "}\n";

static void fb_gpu_blur_release(FbGpu *g) {
    if (!g) return;
    if (g->blur_srv_a) g->blur_srv_a->Release();
    if (g->blur_srv_b) g->blur_srv_b->Release();
    if (g->blur_rtv_a) g->blur_rtv_a->Release();
    if (g->blur_rtv_b) g->blur_rtv_b->Release();
    if (g->blur_a) g->blur_a->Release();
    if (g->blur_b) g->blur_b->Release();
    g->blur_srv_a = g->blur_srv_b = nullptr;
    g->blur_rtv_a = g->blur_rtv_b = nullptr;
    g->blur_a = g->blur_b = nullptr;
    g->blur_w = 0;
    g->blur_h = 0;
}

static void fb_gpu_destroy(FbGpu *g) {
    if (!g) return;
    fb_gpu_blur_release(g);
    if (g->cb_blur) g->cb_blur->Release();
    if (g->cb_color) g->cb_color->Release();
    if (g->cb_shader) g->cb_shader->Release();
    if (g->cb_shader_vs) g->cb_shader_vs->Release();
    for (auto &kv : g->custom_ps)
        if (kv.second) kv.second->Release();
    g->custom_ps.clear();
    for (auto &kv : g->custom_vs)
        if (kv.second) kv.second->Release();
    g->custom_vs.clear();
    if (g->ps_blur) g->ps_blur->Release();
    if (g->ps_pixelate) g->ps_pixelate->Release();
    if (g->ps_chroma) g->ps_chroma->Release();
    if (g->blend_none) g->blend_none->Release();
    if (g->vb) g->vb->Release();
    for (auto &kv : g->srvs)
        if (kv.second) kv.second->Release();
    for (auto &kv : g->srv_tex)
        if (kv.second) kv.second->Release();
    g->srv_tex.clear();
    g->video_uploaded.clear();
    if (g->white_srv) g->white_srv->Release();
    if (g->sampler_point_wrap) g->sampler_point_wrap->Release();
    if (g->sampler_linear_wrap) g->sampler_linear_wrap->Release();
    if (g->sampler_point) g->sampler_point->Release();
    if (g->sampler_linear) g->sampler_linear->Release();
    if (g->raster) g->raster->Release();
    if (g->blend_add) g->blend_add->Release();
    if (g->blend) g->blend->Release();
    if (g->layout) g->layout->Release();
    if (g->ps) g->ps->Release();
    if (g->vs) g->vs->Release();
    if (g->context) g->context->Release();
    if (g->device) g->device->Release();
    delete g;
}

/* Uploads RGBA8 texels as a premultiplied immutable UNORM texture + SRV (row 0 = top). */
static bool fb_gpu_upload_texture(ID3D11Device *dev, const uint8_t *rgba, int w, int h,
                                  ID3D11ShaderResourceView **out_srv, const char *what, Diag &diag) {
    if (!dev || !rgba || !out_srv || w <= 0 || h <= 0) return false;
    std::vector<uint8_t> buf((size_t)w * (size_t)h * 4);
    for (size_t i = 0, n = (size_t)w * (size_t)h; i < n; i++) {
        const uint8_t *s = rgba + i * 4;
        uint8_t *d = buf.data() + i * 4;
        const unsigned a = s[3];
        d[0] = (uint8_t)((s[0] * a + 127u) / 255u);
        d[1] = (uint8_t)((s[1] * a + 127u) / 255u);
        d[2] = (uint8_t)((s[2] * a + 127u) / 255u);
        d[3] = s[3];
    }
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = buf.data();
    init.SysMemPitch = (UINT)w * 4;
    ID3D11Texture2D *tex = nullptr;
    HRESULT hr = dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr) || !tex) {
        diag.add("CreateTexture2D failed for %s (0x%08lx)", what, (unsigned long)hr);
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView *srv = nullptr;
    hr = dev->CreateShaderResourceView(tex, &sd, &srv);
    tex->Release();
    if (FAILED(hr) || !srv) {
        diag.add("CreateShaderResourceView failed for %s (0x%08lx)", what, (unsigned long)hr);
        return false;
    }
    *out_srv = srv;
    return true;
}

/* M3.4d: creates a DEFAULT-usage RGBA8 video texture (UpdateSubresource per decoded frame). */
static bool fb_gpu_upload_video_texture(ID3D11Device *dev, const uint8_t *rgba, int w, int h,
                                        ID3D11ShaderResourceView **out_srv, ID3D11Texture2D **out_tex,
                                        const char *what, Diag &diag) {
    if (!dev || !rgba || !out_srv || !out_tex || w <= 0 || h <= 0) return false;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = rgba;
    init.SysMemPitch = (UINT)w * 4;
    ID3D11Texture2D *tex = nullptr;
    HRESULT hr = dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr) || !tex) {
        diag.add("CreateTexture2D (video) failed for %s (0x%08lx)", what, (unsigned long)hr);
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0;
    sd.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView *srv = nullptr;
    hr = dev->CreateShaderResourceView(tex, &sd, &srv);
    if (FAILED(hr) || !srv) {
        tex->Release();
        diag.add("CreateShaderResourceView (video) failed for %s (0x%08lx)", what, (unsigned long)hr);
        return false;
    }
    *out_srv = srv;
    *out_tex = tex;
    return true;
}

/* Creates or resizes the blur ping-pong targets (RGBA8 render target + SRV, one mip). */
/* M3.2k: recursive texture collection + GPU vertex budget for particle child families. */
static void fb_p_collect_textures(const ParticleSystem &ps, std::vector<const Texture *> &out) {
    if (ps.tex) out.push_back(ps.tex.get());
    for (const ParticleChild &c : ps.children)
        if (c.sys) fb_p_collect_textures(*c.sys, out);
}

static UINT fb_p_family_quads(const ParticleSystem &ps) {
    const UINT per = (ps.renderer_kind == 2 ? 32u : 1u) * 6u;
    UINT total = (UINT)std::clamp(ps.max, 0, 2000) * per;
    for (const ParticleChild &c : ps.children)
        if (c.sys) total += fb_p_family_quads(*c.sys);
    return total;
}

static bool fb_gpu_blur_ensure(FbGpu *g, int w, int h) {
    if (!g || !g->device || w <= 0 || h <= 0) return false;
    if (g->blur_w == w && g->blur_h == h && g->blur_rtv_a && g->blur_rtv_b) return true;
    fb_gpu_blur_release(g);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = g->device->CreateTexture2D(&td, nullptr, &g->blur_a);
    if (FAILED(hr) || !g->blur_a) {
        fb_gpu_blur_release(g);
        return false;
    }
    hr = g->device->CreateTexture2D(&td, nullptr, &g->blur_b);
    if (FAILED(hr) || !g->blur_b) {
        fb_gpu_blur_release(g);
        return false;
    }
    hr = g->device->CreateRenderTargetView(g->blur_a, nullptr, &g->blur_rtv_a);
    if (FAILED(hr) || !g->blur_rtv_a) {
        fb_gpu_blur_release(g);
        return false;
    }
    hr = g->device->CreateRenderTargetView(g->blur_b, nullptr, &g->blur_rtv_b);
    if (FAILED(hr) || !g->blur_rtv_b) {
        fb_gpu_blur_release(g);
        return false;
    }
    hr = g->device->CreateShaderResourceView(g->blur_a, nullptr, &g->blur_srv_a);
    if (FAILED(hr) || !g->blur_srv_a) {
        fb_gpu_blur_release(g);
        return false;
    }
    hr = g->device->CreateShaderResourceView(g->blur_b, nullptr, &g->blur_srv_b);
    if (FAILED(hr) || !g->blur_srv_b) {
        fb_gpu_blur_release(g);
        return false;
    }
    g->blur_w = w;
    g->blur_h = h;
    return true;
}

static bool fb_gpu_compare(const uint8_t *gpu_rgba, UINT pitch, const uint8_t *cpu_bgra, int w, int h,
                           size_t *out_bad, int *out_max_diff) {
    const size_t total = (size_t)w * (size_t)h;
    size_t bad = 0, extreme = 0;
    int max_diff = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = gpu_rgba + (size_t)y * pitch;
        const uint8_t *cpu = cpu_bgra + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            const uint8_t *g = row + (size_t)x * 4;
            const uint8_t *c = cpu + (size_t)x * 4;
            int d = std::abs((int)g[0] - (int)c[2]);
            d = std::max(d, std::abs((int)g[1] - (int)c[1]));
            d = std::max(d, std::abs((int)g[2] - (int)c[0]));
            d = std::max(d, std::abs((int)g[3] - (int)c[3]));
            if (d > max_diff) max_diff = d;
            /* Per-channel rounding tolerance: <= 4 on at least 99% of pixels. Geometry edges
             * of tiny particle quads can land exactly on a pixel centre: the rasterizer's
             * top-left rule then drops/keeps that single pixel while the CPU point test
             * does the opposite, so up to 0.1% of pixels may differ arbitrarily. */
            if (d > 4) bad++;
            if (d > 16) extreme++;
        }
    }
    if (out_bad) *out_bad = bad;
    if (out_max_diff) *out_max_diff = max_diff;
    return bad * 100 <= total && extreme * 1000 <= total;
}

} // namespace

extern "C" int32_t fb_win_scene_gpu_prepare(FbScene *scene, void *d3d_device, void *d3d_context,
                                            char *diag, size_t diag_len) {
    Diag d;
    auto finish = [&](int32_t rc) {
        fb_finish_diag(d, diag, diag_len);
        return rc;
    };
    if (diag && diag_len > 0) diag[0] = '\0';
    if (!scene || !d3d_device || !d3d_context) {
        d.add("gpu prepare: invalid arguments");
        return finish(-1);
    }
    ID3D11Device *dev = reinterpret_cast<ID3D11Device *>(d3d_device);
    ID3D11DeviceContext *ctx = reinterpret_cast<ID3D11DeviceContext *>(d3d_context);
    if (scene->gpu && scene->gpu->prepared && scene->gpu->device == dev) return finish(0);
    if (scene->gpu) {
        fb_gpu_destroy(scene->gpu);
        scene->gpu = nullptr;
    }
    FbGpu *g = nullptr;
    try {
        g = new FbGpu();
        ID3DBlob *vsb = nullptr, *psb = nullptr, *errb = nullptr;
        auto fail = [&](int32_t rc) -> int32_t {
            if (vsb) vsb->Release();
            if (psb) psb->Release();
            if (errb) errb->Release();
            fb_gpu_destroy(g);
            g = nullptr;
            return finish(rc);
        };
        HRESULT hr = D3DCompile(kFbGpuVS, sizeof(kFbGpuVS) - 1, "fb_scene_vs", nullptr, nullptr, "main", "vs_4_0",
                                0, 0, &vsb, &errb);
        if (FAILED(hr) || !vsb) {
            const char *msg = errb ? reinterpret_cast<const char *>(errb->GetBufferPointer()) : "unknown error";
            d.add("vertex shader compile failed (0x%08lx): %.300s", (unsigned long)hr, msg);
            return fail(-2);
        }
        if (errb) {
            errb->Release();
            errb = nullptr;
        }
        hr = D3DCompile(kFbGpuPS, sizeof(kFbGpuPS) - 1, "fb_scene_ps", nullptr, nullptr, "main", "ps_4_0", 0, 0,
                        &psb, &errb);
        if (FAILED(hr) || !psb) {
            const char *msg = errb ? reinterpret_cast<const char *>(errb->GetBufferPointer()) : "unknown error";
            d.add("pixel shader compile failed (0x%08lx): %.300s", (unsigned long)hr, msg);
            return fail(-2);
        }
        if (errb) {
            errb->Release();
            errb = nullptr;
        }
        hr = dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g->vs);
        if (FAILED(hr) || !g->vs) {
            d.add("CreateVertexShader failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        const D3D11_INPUT_ELEMENT_DESC elems[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(FbGpuVertex, x),
             D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, (UINT)offsetof(FbGpuVertex, u),
             D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(FbGpuVertex, r),
             D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        hr = dev->CreateInputLayout(elems, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &g->layout);
        if (FAILED(hr) || !g->layout) {
            d.add("CreateInputLayout failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        hr = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->ps);
        if (FAILED(hr) || !g->ps) {
            d.add("CreatePixelShader failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        vsb->Release();
        vsb = nullptr;
        psb->Release();
        psb = nullptr;

        /* M3.2d blur pixel shader (uses the same vertex layout/input layout). */
        hr = D3DCompile(kFbGpuBlurPS, sizeof(kFbGpuBlurPS) - 1, "fb_scene_blur_ps", nullptr, nullptr, "main",
                        "ps_4_0", 0, 0, &psb, &errb);
        if (FAILED(hr) || !psb) {
            const char *msg = errb ? reinterpret_cast<const char *>(errb->GetBufferPointer()) : "unknown error";
            d.add("blur pixel shader compile failed (0x%08lx): %.300s", (unsigned long)hr, msg);
            return fail(-2);
        }
        if (errb) {
            errb->Release();
            errb = nullptr;
        }
        hr = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->ps_blur);
        psb->Release();
        psb = nullptr;
        if (FAILED(hr) || !g->ps_blur) {
            d.add("CreatePixelShader (blur) failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        /* M3.2z pixelate pixel shader. */
        hr = D3DCompile(kFbGpuPixelatePS, sizeof(kFbGpuPixelatePS) - 1, "fb_scene_pixelate_ps", nullptr, nullptr,
                        "main", "ps_4_0", 0, 0, &psb, &errb);
        if (FAILED(hr) || !psb) {
            const char *msg = errb ? reinterpret_cast<const char *>(errb->GetBufferPointer()) : "unknown error";
            d.add("pixelate pixel shader compile failed (0x%08lx): %.300s", (unsigned long)hr, msg);
            return fail(-2);
        }
        if (errb) {
            errb->Release();
            errb = nullptr;
        }
        hr = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->ps_pixelate);
        psb->Release();
        psb = nullptr;
        if (FAILED(hr) || !g->ps_pixelate) {
            d.add("CreatePixelShader (pixelate) failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        /* M3.3a chromatic aberration pixel shader. */
        hr = D3DCompile(kFbGpuChromaPS, sizeof(kFbGpuChromaPS) - 1, "fb_scene_chroma_ps", nullptr, nullptr,
                        "main", "ps_4_0", 0, 0, &psb, &errb);
        if (FAILED(hr) || !psb) {
            const char *msg = errb ? reinterpret_cast<const char *>(errb->GetBufferPointer()) : "unknown error";
            d.add("chroma pixel shader compile failed (0x%08lx): %.300s", (unsigned long)hr, msg);
            return fail(-2);
        }
        if (errb) {
            errb->Release();
            errb = nullptr;
        }
        hr = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g->ps_chroma);
        psb->Release();
        psb = nullptr;
        if (FAILED(hr) || !g->ps_chroma) {
            d.add("CreatePixelShader (chroma) failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }

        D3D11_BLEND_DESC bd = {};
        bd.AlphaToCoverageEnable = FALSE;
        bd.IndependentBlendEnable = FALSE;
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        hr = dev->CreateBlendState(&bd, &g->blend);
        if (FAILED(hr) || !g->blend) {
            d.add("CreateBlendState failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        hr = dev->CreateBlendState(&bd, &g->blend_add);
        if (FAILED(hr) || !g->blend_add) {
            d.add("CreateBlendState (additive) failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        bd.RenderTarget[0].BlendEnable = FALSE;
        hr = dev->CreateBlendState(&bd, &g->blend_none);
        if (FAILED(hr) || !g->blend_none) {
            d.add("CreateBlendState (none) failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        {
            D3D11_BUFFER_DESC cbd = {};
            cbd.ByteWidth = 16;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            hr = dev->CreateBuffer(&cbd, nullptr, &g->cb_blur);
            if (FAILED(hr) || !g->cb_blur) {
                d.add("CreateBuffer (blur constants) failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
        }
        {
            D3D11_BUFFER_DESC cbd = {};
            cbd.ByteWidth = 256;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            hr = dev->CreateBuffer(&cbd, nullptr, &g->cb_shader);
            if (FAILED(hr) || !g->cb_shader) {
                d.add("CreateBuffer (shader constants) failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
            hr = dev->CreateBuffer(&cbd, nullptr, &g->cb_shader_vs);
            if (FAILED(hr) || !g->cb_shader_vs) {
                d.add("CreateBuffer (vertex shader constants) failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
        }
        {
            D3D11_BUFFER_DESC cbd = {};
            cbd.ByteWidth = 64;
            cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            hr = dev->CreateBuffer(&cbd, nullptr, &g->cb_color);
            if (FAILED(hr) || !g->cb_color) {
                d.add("CreateBuffer (color constants) failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
        }
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        rd.ScissorEnable = FALSE;
        hr = dev->CreateRasterizerState(&rd, &g->raster);
        if (FAILED(hr) || !g->raster) {
            d.add("CreateRasterizerState failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        for (int pass = 0; pass < 4; pass++) {
            D3D11_SAMPLER_DESC sd = {};
            sd.Filter = (pass == 0 || pass == 2) ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW =
                (pass < 2) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MinLOD = 0;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            ID3D11SamplerState **slot = pass == 0   ? &g->sampler_linear
                                        : pass == 1 ? &g->sampler_point
                                        : pass == 2 ? &g->sampler_linear_wrap
                                                    : &g->sampler_point_wrap;
            hr = dev->CreateSamplerState(&sd, slot);
            if (FAILED(hr) || !*slot) {
                d.add("CreateSamplerState failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
        }

        const uint8_t white[4] = {255, 255, 255, 255};
        if (!fb_gpu_upload_texture(dev, white, 1, 1, &g->white_srv, "solid white", d)) return fail(-4);

        UINT active = 0;
        UINT particle_verts = 0;
        UINT puppet_verts = 0;
        UINT model_verts = 0;
        UINT blur_quads = 0;
        for (const Layer &L : scene->layers) {
            if (L.skip || L.w <= 0 || L.h <= 0) continue;
            active++;
            if (L.kind == LayerKind::Model && L.model3d) {
                for (const Model3D::Part &mp : L.model3d->parts) model_verts += (UINT)mp.tris.size() * 3;
            }
            if (L.kind != LayerKind::Particle) {
                for (const LayerEffect &ef : L.effects) {
                    if (ef.kind == EffectKind::DirectionalBlur) {
                        const int r = std::clamp(
                            (int)std::llround(std::clamp(ef.dir_length, 0.0, 8.0) * kBlurPxPerScale * 0.5), 0,
                            kMaxBlurRadiusPx);
                        if (r > 0) {
                            blur_quads++;
                            break;
                        }
                        continue;
                    }
                    if (ef.kind == EffectKind::Glow || ef.kind == EffectKind::Bloom) {
                        if (ef.glow_intensity > 0.0) {
                            blur_quads++;
                            break;
                        }
                        continue;
                    }
                    if (ef.kind == EffectKind::Pixelate) {
                        const int bx = std::clamp((int)std::llround(std::clamp(ef.pixel_x, 0.0, 8.0) * kBlurPxPerScale),
                                                  1, kMaxBlurRadiusPx);
                        const int by = std::clamp((int)std::llround(std::clamp(ef.pixel_y, 0.0, 8.0) * kBlurPxPerScale),
                                                  1, kMaxBlurRadiusPx);
                        if (bx > 1 || by > 1) {
                            blur_quads++;
                            break;
                        }
                        continue;
                    }
                    if (ef.kind == EffectKind::ChromaticAberration) {
                        if (ef.chroma_strength > 0.0) {
                            blur_quads++;
                            break;
                        }
                        continue;
                    }
                    if (ef.kind == EffectKind::CustomShader) {
                        if (!ef.shader_passes.empty() && ef.shader_passes[0] && ef.shader_passes[0]->valid) {
                            blur_quads++;
                            break;
                        }
                        continue;
                    }
                    if (ef.kind != EffectKind::Blur) continue;
                    int brx = std::clamp((int)std::llround(ef.blur_x * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
                    int bry = std::clamp((int)std::llround(ef.blur_y * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
                    if (brx > 0 || bry > 0) {
                        blur_quads++;
                        break;
                    }
                }
            }
            if (L.kind == LayerKind::Particle && L.particle) {
                std::vector<const Texture *> pts;
                fb_p_collect_textures(*L.particle, pts);
                for (const Texture *t : pts) {
                    if (!t) continue;
                    for (int img = 0; img < t->image_count(); img++) {
                        if (!t->valid_image(img)) continue;
                        auto key = std::make_pair(t, img);
                        if (g->srvs.find(key) != g->srvs.end()) continue;
                        ID3D11ShaderResourceView *srv = nullptr;
                        if (!fb_gpu_upload_texture(dev, t->image_rgba(img), t->image_w(img), t->image_h(img), &srv,
                                                   L.label.c_str(), d))
                            return fail(-4);
                        g->srvs[key] = srv;
                    }
                }
                particle_verts += fb_p_family_quads(*L.particle);
                continue;
            }
            if (L.kind == LayerKind::Model) {
                if (!L.model3d) continue;
                for (const Model3D::Part &mp : L.model3d->parts) {
                    const Texture *mt = mp.tex.get();
                    if (!mt) continue;
                    for (int img = 0; img < mt->image_count(); img++) {
                        if (!mt->valid_image(img)) continue;
                        auto key = std::make_pair(mt, img);
                        if (g->srvs.find(key) != g->srvs.end()) continue;
                        ID3D11ShaderResourceView *msrv = nullptr;
                        if (!fb_gpu_upload_texture(dev, mt->image_rgba(img), mt->image_w(img), mt->image_h(img), &msrv,
                                                   L.label.c_str(), d))
                            return fail(-4);
                        g->srvs[key] = msrv;
                    }
                }
                continue;
            }
            const Texture *t = nullptr;
            if (L.kind == LayerKind::Image || L.kind == LayerKind::Puppet) t = L.tex.get();
            if (L.kind == LayerKind::Puppet && L.puppet) {
                puppet_verts += (UINT)(L.puppet->indices.size() / 3) * 6; /* one 4-vertex quad per triangle */
                for (const PuppetChannelMesh &ch : L.puppet->channels) {
                    const Texture *ct = ch.tex.get();
                    if (!ct) continue;
                    puppet_verts += (UINT)(ch.indices.size() / 3) * 6;
                    for (int img = 0; img < ct->image_count(); img++) {
                        if (!ct->valid_image(img)) continue;
                        auto key = std::make_pair(ct, img);
                        if (g->srvs.find(key) != g->srvs.end()) continue;
                        ID3D11ShaderResourceView *csrv = nullptr;
                        if (!fb_gpu_upload_texture(dev, ct->image_rgba(img), ct->image_w(img), ct->image_h(img), &csrv,
                                                   L.label.c_str(), d))
                            return fail(-4);
                        g->srvs[key] = csrv;
                    }
                }
            }
            if (!t) continue;
            for (int img = 0; img < t->image_count(); img++) {
                if (!t->valid_image(img)) continue;
                auto key = std::make_pair(t, img);
                if (g->srvs.find(key) != g->srvs.end()) continue;
                ID3D11ShaderResourceView *srv = nullptr;
                if (t->is_video && img == 0) {
                    ID3D11Texture2D *vtex = nullptr;
                    if (!fb_gpu_upload_video_texture(dev, t->image_rgba(0), t->image_w(0), t->image_h(0), &srv,
                                                     &vtex, L.label.c_str(), d))
                        return fail(-4);
                    g->srv_tex[key] = vtex;
                    g->video_uploaded[t] = 0;
                } else if (!fb_gpu_upload_texture(dev, t->image_rgba(img), t->image_w(img), t->image_h(img), &srv,
                                                  L.label.c_str(), d)) {
                    return fail(-4);
                }
                g->srvs[key] = srv;
            }
        }
        UINT cap = std::max<UINT>(1, active) * 6 + particle_verts + puppet_verts + model_verts + blur_quads * 6;
        if (cap > 1200000) cap = 1200000; /* ponytail: rope particles reserve 32 quads each; cap ~38 MB */
        D3D11_BUFFER_DESC vbd = {};
        vbd.ByteWidth = cap * (UINT)sizeof(FbGpuVertex);
        vbd.Usage = D3D11_USAGE_DYNAMIC;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        hr = dev->CreateBuffer(&vbd, nullptr, &g->vb);
        if (FAILED(hr) || !g->vb) {
            d.add("CreateBuffer failed (0x%08lx)", (unsigned long)hr);
            return fail(-3);
        }
        g->vb_verts = cap;
        g->device = dev;
        dev->AddRef();
        g->context = ctx;
        ctx->AddRef();
        g->prepared = true;
        scene->gpu = g;
        return finish(0);
    } catch (const std::bad_alloc &) {
        d.add("gpu prepare: out of memory");
        if (g && scene->gpu != g) fb_gpu_destroy(g);
        return finish(-5);
    } catch (...) {
        d.add("gpu prepare: internal error");
        if (g && scene->gpu != g) fb_gpu_destroy(g);
        return finish(-5);
    }
}

extern "C" int32_t fb_win_scene_gpu_draw(FbScene *scene, void *d3d_context, void *rtv,
                                         int32_t out_w, int32_t out_h, double cursor_nx, double cursor_ny) {
    if (!scene || !scene->gpu || !scene->gpu->prepared) return -2;
    if (!d3d_context || !rtv || out_w <= 0 || out_h <= 0) return -1;
    FbGpu *g = scene->gpu;
    ID3D11DeviceContext *ctx = reinterpret_cast<ID3D11DeviceContext *>(d3d_context);
    ID3D11RenderTargetView *view = reinterpret_cast<ID3D11RenderTargetView *>(rtv);
    double nx = cursor_nx, ny = cursor_ny;
    if (!std::isfinite(nx)) nx = 0.0;
    if (!std::isfinite(ny)) ny = 0.0;
    nx = std::clamp(nx, -0.5, 0.5);
    ny = std::clamp(ny, -0.5, 0.5);
    const double cover = std::max((double)out_w / scene->ortho_w, (double)out_h / scene->ortho_h);
    const double vis_w = (double)out_w / cover, vis_h = (double)out_h / cover;
    const double scene_left = scene->ortho_w * 0.5 - vis_w * 0.5;
    const double scene_top = scene->ortho_h * 0.5 + vis_h * 0.5;

    struct DrawItem {
        UINT start;
        ID3D11ShaderResourceView *srv;
        bool point;
        bool wrap;
        int blend; /* 0 premultiplied alpha, 1 additive (particles) */
        bool blur; /* M3.2d: render via offscreen ping-pong blur before compositing */
        int blur_x, blur_y; /* box radii in pixels (0..64) */
        UINT comp; /* vertex offset of the fullscreen composite quad */
        ColorXf xf; /* M3.2t per-draw color transform (identity default) */
        ColorPost post; /* M3.2u/v per-draw vibrance/posterize/threshold */
        bool dir_blur = false; /* M3.2w directional blur (uses dir_x/dir_y/dir_r instead of blur_x/y) */
        float dir_x = 0.0f, dir_y = 0.0f;
        int dir_r = 0;
        bool glow = false; /* M3.2x additive blurred glow before the sharp layer */
        float glow_intensity = 1.0f;
        bool bright_pass = false; /* M3.2y bloom: bright-pass applied on the blur-target pass */
        float bright_threshold = 0.5f;
        bool pixelate = false; /* M3.2z pixelate between the layer render and composite */
        int px_bx = 1, px_by = 1;
        bool chroma = false; /* M3.3a radial chromatic aberration pass */
        float chroma_strength = 0.0f;
        bool shader = false; /* M3.4a/c custom GLSL-subset post-effect shader chain */
        std::vector<ShaderPassLook> sh_passes; /* M3.4b/c evaluated per-pass uniforms */
        UINT count = 6; /* M3.5a vertices in this draw (3 per model triangle, 6 per quad) */
    };
    try {
        fb_scene_set_view(*scene, (double)out_w, (double)out_h);
        fb_build_eval(*scene);
        fb_cursor_events(*scene, scene->anim_time);
        const std::vector<Layer> &layers_now = scene->animated ? scene->eval_layers : scene->layers;
        std::vector<DrawItem> items;
        items.reserve(layers_now.size());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        HRESULT hr = ctx->Map(g->vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) return -3;
        FbGpuVertex *verts = reinterpret_cast<FbGpuVertex *>(mapped.pData);
        UINT cursor = 0;
        bool overflow = false;
        for (const Layer &L : layers_now) {
            if (L.skip || L.w <= 0 || L.h <= 0) continue;
            if (L.kind == LayerKind::Model) {
                /* M3.5a: 3D model layer (flat-shaded premultiplied triangles, painter order). */
                if (!L.model3d) continue;
                LayerLook ml;
                fb_layer_look(*scene, L, scene->anim_time, ml);
                const double mbr = std::clamp(L.brightness, 0.0, 1.0);
                const double mla = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * ml.alpha_mul, 0.0, 1.0);
                const double mcr = std::clamp(L.cr * mbr * ml.tint_r, 0.0, 1.0);
                const double mcg = std::clamp(L.cg * mbr * ml.tint_g, 0.0, 1.0);
                const double mcb = std::clamp(L.cb * mbr * ml.tint_b, 0.0, 1.0);
                std::vector<M3DrawTri> mtris;
                if (!fb_m3_project(L, *L.model3d, mtris, mcr, mcg, mcb, mla)) continue;
                const UINT mcount = (UINT)mtris.size() * 3;
                if (cursor + mcount > g->vb_verts) {
                    overflow = true;
                    break;
                }
                /* M3.5b: triangles carry their part texture; flush a DrawItem per texture run. */
                ID3D11ShaderResourceView *cur_srv = g->white_srv;
                bool cur_point = true;
                UINT run_start = cursor;
                UINT run_count = 0;
                auto flush_run = [&]() {
                    if (run_count == 0) return;
                    DrawItem mi{};
                    mi.start = run_start;
                    mi.srv = cur_srv;
                    mi.point = cur_point;
                    mi.wrap = false;
                    mi.blend = 0;
                    mi.count = run_count;
                    items.push_back(mi);
                    run_count = 0;
                };
                for (const M3DrawTri &t : mtris) {
                    ID3D11ShaderResourceView *tsrv = g->white_srv;
                    bool tpoint = true;
                    if (t.tex) {
                        auto sit = g->srvs.find(std::make_pair(t.tex, 0));
                        if (sit == g->srvs.end()) continue;
                        tsrv = sit->second;
                        tpoint = t.tex->nearest;
                    }
                    if (run_count > 0 && (tsrv != cur_srv || tpoint != cur_point)) flush_run();
                    if (run_count == 0) {
                        cur_srv = tsrv;
                        cur_point = tpoint;
                        run_start = cursor;
                    }
                    for (int k = 0; k < 3; k++) {
                        const double px = (t.sx[k] - scene_left) * cover;
                        const double py = (scene_top - t.sy[k]) * cover;
                        FbGpuVertex &vv = verts[cursor++];
                        vv.x = (float)((px / (double)out_w) * 2.0 - 1.0);
                        vv.y = (float)(1.0 - (py / (double)out_h) * 2.0);
                        vv.u = (float)t.u[k];
                        vv.v = (float)t.v[k];
                        vv.r = t.r[k];
                        vv.g = t.g[k];
                        vv.b = t.b[k];
                        vv.a = t.a;
                    }
                    run_count += 3;
                }
                flush_run();
                continue;
            }
            if (L.kind == LayerKind::Particle) {
                if (!L.particle || !L.particle->tex) continue;
                ParticleSystem &ps = *L.particle;
                std::map<std::string, ScriptValue> ctx_lp, ctx_sp;
                ScriptCtx pctx = fb_make_script_ctx(*scene, L, scene->anim_time, ctx_lp, ctx_sp);
                fb_p_advance_to(ps, scene->anim_time, &pctx);
                LayerLook plook;
                fb_layer_look(*scene, L, scene->anim_time, plook);
                double poff_x = 0.0, poff_y = 0.0;
                fb_parallax_offset(*scene, L, nx, ny, poff_x, poff_y);
                Mat2 PWroot = L.world;
                PWroot.tx += poff_x;
                PWroot.ty += poff_y;
                if (ps.world_space) PWroot = Mat2();
                if (!fb_mat_finite(PWroot)) continue;
                const double lbr = std::clamp(L.brightness, 0.0, 1.0);
                const double lr = std::clamp(L.cr * lbr * plook.tint_r, 0.0, 1.0);
                const double lg = std::clamp(L.cg * lbr * plook.tint_g, 0.0, 1.0);
                const double lb = std::clamp(L.cb * lbr * plook.tint_b, 0.0, 1.0);
                const double pla = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * plook.alpha_mul, 0.0, 1.0);
                const double dxs[4] = {-1, 1, 1, -1};
                const double dys[4] = {1, 1, -1, -1};
                const float uu[4] = {0.0f, 1.0f, 1.0f, 0.0f};
                const float vv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
                const int order[6] = {0, 1, 2, 0, 2, 3};
                auto emit_sys = [&](auto &&self, ParticleSystem &sys, const Mat2 &X) -> void {
                    if (overflow) return;
                    Mat2 PW = fb_mat_mul(PWroot, X);
                    if (fb_mat_finite(PW) && sys.tex) {
                        const double pdet = PW.a * PW.d - PW.b * PW.c;
                        if (std::isfinite(pdet) && std::fabs(pdet) >= 1e-12) {
                            const Texture *ptex = sys.tex.get();
                            for (const ParticleAlive &pt : sys.parts) {
                                if (!pt.alive) continue;
                                ParticleLook pl;
                                fb_p_look(sys, pt, pl);
                                const double alpha = pl.alpha * pla;
                                if (alpha <= 0.0 || pl.size <= 0.0) continue;
                                if (cursor + 6 > g->vb_verts) {
                                    overflow = true;
                                    break;
                                }
                                int img_idx = 0;
                                double fu0 = 0, fv0 = 0, fax = 1, fay = 0, fbx = 0, fby = 1;
                                if (!ptex->frames.empty()) {
                                    const TexFrame &fr = ptex->frames[(size_t)pl.frame];
                                    if (!ptex->valid_image(fr.image)) continue;
                                    img_idx = fr.image;
                                    fu0 = fr.u0;
                                    fv0 = fr.v0;
                                    fax = fr.ax;
                                    fay = fr.ay;
                                    fbx = fr.bx;
                                    fby = fr.by;
                                }
                                auto sit = g->srvs.find(std::make_pair(ptex, img_idx));
                                if (sit == g->srvs.end()) continue;
                                const float cr = (float)(pl.r * lr * alpha), cg = (float)(pl.g * lg * alpha);
                                const float cb = (float)(pl.b * lb * alpha), ca = (float)alpha;
                                const double ppx = pt.px + pl.dx, ppy = pt.py + pl.dy;
                                auto emit_quad = [&](double qx, double qy, double qw, double ql, double qrot) {
                                    if (qw <= 0.0 || ql <= 0.0) return;
                                    if (cursor + 6 > g->vb_verts) {
                                        overflow = true;
                                        return;
                                    }
                                    const double half_w = qw * 0.5, half_h = ql * 0.5;
                                    const double pca = std::cos(qrot), psa = std::sin(qrot);
                                    FbGpuVertex corner[4];
                                    for (int k = 0; k < 4; k++) {
                                        const double lx = qx + pca * (dxs[k] * half_w) - psa * (dys[k] * half_h);
                                        const double ly = qy + psa * (dxs[k] * half_w) + pca * (dys[k] * half_h);
                                        const double sx = PW.a * lx + PW.b * ly + PW.tx;
                                        const double sy = PW.c * lx + PW.d * ly + PW.ty;
                                        const double px = (sx - scene_left) * cover;
                                        const double py = (scene_top - sy) * cover;
                                        corner[k].x = (float)((px / (double)out_w) * 2.0 - 1.0);
                                        corner[k].y = (float)(1.0 - (py / (double)out_h) * 2.0);
                                        corner[k].u = (float)(fu0 + fax * uu[k] + fbx * vv[k]);
                                        corner[k].v = (float)(fv0 + fay * uu[k] + fby * vv[k]);
                                        corner[k].r = cr;
                                        corner[k].g = cg;
                                        corner[k].b = cb;
                                        corner[k].a = ca;
                                    }
                                    for (int k = 0; k < 6; k++) verts[cursor + k] = corner[order[k]];
                                    items.push_back({cursor, sit->second, ptex->nearest, false,
                                                     sys.additive ? 1 : 0, false, 0, 0, 0, plook.xf, plook.post});
                                    cursor += 6;
                                };
                                if (sys.renderer_kind == 2) {
                                    const double cutoff = pt.age - sys.trail_length;
                                    int first = 0;
                                    while (first + 1 < pt.hist_count && pt.hist[first].t < cutoff) first++;
                                    for (int hi = first + 1; hi < pt.hist_count && !overflow; hi++) {
                                        const double x0 = pt.hist[hi - 1].x, y0 = pt.hist[hi - 1].y;
                                        const double x1 = pt.hist[hi].x, y1 = pt.hist[hi].y;
                                        const double dx = x1 - x0, dy = y1 - y0;
                                        const double len = std::hypot(dx, dy);
                                        if (len < 1e-9) continue;
                                        emit_quad((x0 + x1) * 0.5 + pl.dx, (y0 + y1) * 0.5 + pl.dy, pl.size, len,
                                                  std::atan2(-dx, dy));
                                    }
                                    if (overflow) break;
                                } else {
                                    emit_quad(ppx, ppy, pl.size, pl.len, pl.rot);
                                }
                            }
                        }
                    }
                    for (const ParticleChild &c : sys.children) {
                        if (c.sys) self(self, *c.sys, fb_p_child_xf(c, X));
                    }
                };
                emit_sys(emit_sys, ps, Mat2());
                if (overflow) break;
                continue;
            }
            if (L.kind == LayerKind::Puppet) {
                if (!L.puppet || !L.tex || !L.tex->valid_image(0)) continue;
                const Texture *ptx = L.tex.get();
                auto pit = g->srvs.find(std::make_pair(ptx, 0));
                if (pit == g->srvs.end()) continue;
                double poff_x = 0.0, poff_y = 0.0;
                fb_parallax_offset(*scene, L, nx, ny, poff_x, poff_y);
                Mat2 PW = L.world;
                PW.tx += poff_x;
                PW.ty += poff_y;
                if (!fb_mat_finite(PW)) continue;
                LayerLook plook;
                fb_layer_look(*scene, L, scene->anim_time, plook);
                const double pbr = std::clamp(L.brightness, 0.0, 1.0);
                const double pla = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * plook.alpha_mul, 0.0, 1.0);
                const float pcr = (float)(std::clamp(L.cr * pbr * plook.tint_r, 0.0, 1.0) * pla);
                const float pcg = (float)(std::clamp(L.cg * pbr * plook.tint_g, 0.0, 1.0) * pla);
                const float pcb = (float)(std::clamp(L.cb * pbr * plook.tint_b, 0.0, 1.0) * pla);
                const float pca = (float)pla;
                const std::vector<PuppetVertex> &pvs = L.puppet->verts;
                const std::vector<uint32_t> &pis = L.puppet->indices;
                const bool phas_pose = L.pose && L.pose->vx.size() == pvs.size() && L.pose->vy.size() == pvs.size();
                const int order[6] = {0, 1, 2, 0, 2, 3};
                for (size_t ti = 0; ti + 2 < pis.size() && !overflow; ti += 3) {
                    if (cursor + 6 > g->vb_verts) {
                        overflow = true;
                        break;
                    }
                    FbGpuVertex corner[4];
                    for (int k = 0; k < 4; k++) {
                        const uint32_t vi = pis[ti + (size_t)(k < 3 ? k : 2)];
                        const PuppetVertex &v = pvs[vi];
                        const double vx = phas_pose ? (double)L.pose->vx[vi] : (double)v.x;
                        const double vy = phas_pose ? (double)L.pose->vy[vi] : (double)v.y;
                        const double sx = PW.a * vx + PW.b * vy + PW.tx;
                        const double sy = PW.c * vx + PW.d * vy + PW.ty;
                        const double px = (sx - scene_left) * cover;
                        const double py = (scene_top - sy) * cover;
                        corner[k].x = (float)((px / (double)out_w) * 2.0 - 1.0);
                        corner[k].y = (float)(1.0 - (py / (double)out_h) * 2.0);
                        corner[k].u = v.u;
                        corner[k].v = v.v;
                        corner[k].r = pcr;
                        corner[k].g = pcg;
                        corner[k].b = pcb;
                        corner[k].a = pca;
                    }
                    for (int k = 0; k < 6; k++) verts[cursor + k] = corner[order[k]];
                    items.push_back({cursor, pit->second, ptx->nearest, false, 0, false, 0, 0, 0, plook.xf, plook.post});
                    cursor += 6;
                }
                /* M3.2r: channel submeshes drawn after the primary mesh, alpha scaled by extra-track weight. */
                for (size_t ci = 0; L.pose && ci < L.puppet->channels.size() && ci < L.pose->ch_weight.size(); ci++) {
                    const PuppetChannelMesh &ch = L.puppet->channels[ci];
                    const double cw = L.pose->ch_weight[ci];
                    if (cw <= 1e-4 || !ch.tex || !ch.tex->valid_image(0)) continue;
                    const Texture *ctx = ch.tex.get();
                    auto cit = g->srvs.find(std::make_pair(ctx, 0));
                    if (cit == g->srvs.end()) continue;
                    const bool ch_pose = ci < L.pose->ch_vx.size() && L.pose->ch_vx[ci].size() == ch.verts.size() &&
                                         L.pose->ch_vy[ci].size() == ch.verts.size();
                    const float cw_mul = (float)cw;
                    for (size_t ti = 0; ti + 2 < ch.indices.size() && !overflow; ti += 3) {
                        if (cursor + 6 > g->vb_verts) {
                            overflow = true;
                            break;
                        }
                        FbGpuVertex c4[4];
                        for (int k = 0; k < 4; k++) {
                            const uint32_t vi = ch.indices[ti + (size_t)(k < 3 ? k : 2)];
                            const PuppetChannelVert &v = ch.verts[vi];
                            const double vx = ch_pose ? (double)L.pose->ch_vx[ci][vi] : (double)v.x;
                            const double vy = ch_pose ? (double)L.pose->ch_vy[ci][vi] : (double)v.y;
                            const double sx = PW.a * vx + PW.b * vy + PW.tx;
                            const double sy = PW.c * vx + PW.d * vy + PW.ty;
                            const double px2 = (sx - scene_left) * cover;
                            const double py2 = (scene_top - sy) * cover;
                            c4[k].x = (float)((px2 / (double)out_w) * 2.0 - 1.0);
                            c4[k].y = (float)(1.0 - (py2 / (double)out_h) * 2.0);
                            c4[k].u = v.u;
                            c4[k].v = v.v;
                            c4[k].r = pcr * cw_mul;
                            c4[k].g = pcg * cw_mul;
                            c4[k].b = pcb * cw_mul;
                            c4[k].a = pca * cw_mul;
                        }
                        for (int k = 0; k < 6; k++) verts[cursor + k] = c4[order[k]];
                        items.push_back({cursor, cit->second, ctx->nearest, false, 0, false, 0, 0, 0, plook.xf, plook.post});
                        cursor += 6;
                    }
                    if (overflow) break;
                }
                if (overflow) break;
                continue;
            }
            if (cursor + 6 > g->vb_verts) {
                overflow = true;
                break;
            }
            double off_x = 0.0, off_y = 0.0;
            fb_parallax_offset(*scene, L, nx, ny, off_x, off_y);
            Mat2 W = L.world;
            W.tx += off_x;
            W.ty += off_y;
            if (!fb_mat_finite(W)) continue;
            const double det = W.a * W.d - W.b * W.c;
            if (!std::isfinite(det) || std::fabs(det) < 1e-12) continue;
            ID3D11ShaderResourceView *srv = g->white_srv;
            bool point = true;
            LayerLook look;
            fb_layer_look(*scene, L, scene->anim_time, look);
            double sp_u0 = 0.0, sp_v0 = 0.0, sp_ax = 1.0, sp_ay = 0.0, sp_bx = 0.0, sp_by = 1.0;
            if (L.kind == LayerKind::Image) {
                const Texture *t = L.tex.get();
                if (!t) continue;
                int img_idx = 0;
                if (L.sprite && !t->frames.empty()) {
                    int fi = fb_sprite_frame_at(*t, scene->anim_time);
                    if (fi >= 0 && fi < (int)t->frames.size()) {
                        const TexFrame &fr = t->frames[(size_t)fi];
                        if (t->valid_image(fr.image)) {
                            img_idx = fr.image;
                            sp_u0 = fr.u0;
                            sp_v0 = fr.v0;
                            sp_ax = fr.ax;
                            sp_ay = fr.ay;
                            sp_bx = fr.bx;
                            sp_by = fr.by;
                        }
                    }
                }
                if (t->is_video) {
                    Texture *mt = const_cast<Texture *>(t);
                    fb_video_tex_update(*mt, scene->anim_time);
                    auto tit = g->srv_tex.find(std::make_pair(t, img_idx));
                    if (tit != g->srv_tex.end() && tit->second) {
                        uint64_t &up = g->video_uploaded[t];
                        if (up != mt->video_frame_id) {
                            ctx->UpdateSubresource(tit->second, 0, nullptr, mt->rgba.data(), (UINT)mt->w * 4, 0);
                            up = mt->video_frame_id;
                        }
                    }
                }
                auto it = g->srvs.find(std::make_pair(t, img_idx));
                if (it == g->srvs.end()) continue;
                srv = it->second;
                point = t->nearest;
            }
            const double hw = L.w * 0.5, hh = L.h * 0.5;
            const double cdx[4] = {-hw, hw, hw, -hw};
            const double cdy[4] = {-hh, -hh, hh, hh};
            const float uu[4] = {0.0f, 1.0f, 1.0f, 0.0f};
            const float vv[4] = {1.0f, 1.0f, 0.0f, 0.0f};
            const double br = std::clamp(L.brightness, 0.0, 1.0);
            const double la = std::clamp(std::clamp(L.alpha, 0.0, 1.0) * look.alpha_mul, 0.0, 1.0);
            const double rr = std::clamp(L.cr * br * look.tint_r, 0.0, 1.0);
            const double rg = std::clamp(L.cg * br * look.tint_g, 0.0, 1.0);
            const double rb = std::clamp(L.cb * br * look.tint_b, 0.0, 1.0);
            const float cr = (float)(rr * la), cg = (float)(rg * la);
            const float cb = (float)(rb * la), ca = (float)la;
            FbGpuVertex corner[4];
            for (int k = 0; k < 4; k++) {
                const double sx = W.a * cdx[k] + W.b * cdy[k] + W.tx;
                const double sy = W.c * cdx[k] + W.d * cdy[k] + W.ty;
                const double px = (sx - scene_left) * cover;
                const double py = (scene_top - sy) * cover;
                corner[k].x = (float)((px / (double)out_w) * 2.0 - 1.0);
                corner[k].y = (float)(1.0 - (py / (double)out_h) * 2.0);
                double tu = sp_u0 + sp_ax * uu[k] + sp_bx * vv[k];
                double tv = sp_v0 + sp_ay * uu[k] + sp_by * vv[k];
                if (look.has_scroll) {
                    tu = tu * look.u_scale + look.u_add;
                    tv = tv * look.v_scale + look.v_add;
                }
                corner[k].u = (float)tu;
                corner[k].v = (float)tv;
                corner[k].r = cr;
                corner[k].g = cg;
                corner[k].b = cb;
                corner[k].a = ca;
            }
            const int order[6] = {0, 1, 2, 0, 2, 3};
            for (int k = 0; k < 6; k++) verts[cursor + k] = corner[order[k]];
            int brx = 0, bry = 0;
            bool dir_blur = false;
            float dir_x = 0.0f, dir_y = 0.0f;
            int dir_r = 0;
            if (look.has_blur) {
                if (look.blur_dir) {
                    dir_blur = look.blur_radius > 0;
                    dir_r = look.blur_radius;
                    dir_x = (float)(look.blur_dx / (double)out_w);
                    dir_y = (float)(look.blur_dy / (double)out_h);
                } else {
                    brx = std::clamp((int)std::llround(look.blur_x * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
                    bry = std::clamp((int)std::llround(look.blur_y * kBlurPxPerScale), 0, kMaxBlurRadiusPx);
                }
            }
            const bool do_px = look.pixelate && (look.pixel_bx > 1 || look.pixel_by > 1);
            const bool do_chroma = look.chroma && look.chroma_strength > 0.0;
            const bool do_shader = look.shader && !look.shader_passes.empty();
            items.push_back({cursor, srv, point, look.has_scroll, 0,
                             dir_blur || brx > 0 || bry > 0 || look.glow || do_px || do_chroma || do_shader, brx,
                             bry, 0, look.xf, look.post, dir_blur, dir_x, dir_y, dir_r, look.glow,
                             (float)look.glow_intensity, look.glow_bright_pass, (float)look.glow_threshold, do_px,
                             look.pixel_bx, look.pixel_by, do_chroma, (float)look.chroma_strength, do_shader,
                             look.shader_passes});
            cursor += 6;
        }
        /* M3.2d: one fullscreen composite quad per blur layer (white, UV 0..1 top-left). */
        for (DrawItem &it : items) {
            if (!it.blur) continue;
            if (cursor + 6 > g->vb_verts) {
                overflow = true;
                break;
            }
            const float qx[4] = {-1.0f, 1.0f, 1.0f, -1.0f};
            const float qy[4] = {1.0f, 1.0f, -1.0f, -1.0f};
            const float qu[4] = {0.0f, 1.0f, 1.0f, 0.0f};
            const float qv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
            FbGpuVertex quad[4];
            for (int k = 0; k < 4; k++) {
                quad[k].x = qx[k];
                quad[k].y = qy[k];
                quad[k].u = qu[k];
                quad[k].v = qv[k];
                quad[k].r = it.glow ? it.glow_intensity : 1.0f;
                quad[k].g = it.glow ? it.glow_intensity : 1.0f;
                quad[k].b = it.glow ? it.glow_intensity : 1.0f;
                quad[k].a = 1.0f;
            }
            const int qorder[6] = {0, 1, 2, 0, 2, 3};
            for (int k = 0; k < 6; k++) verts[cursor + k] = quad[qorder[k]];
            it.comp = cursor;
            cursor += 6;
        }
        ctx->Unmap(g->vb, 0);
        if (overflow) return -3;

        const float clear[4] = {(float)scene->clear_r, (float)scene->clear_g, (float)scene->clear_b, 1.0f};
        ctx->ClearRenderTargetView(view, clear);
        ID3D11RenderTargetView *rtvs[1] = {view};
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        D3D11_VIEWPORT vp = {};
        vp.Width = (FLOAT)out_w;
        vp.Height = (FLOAT)out_h;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(g->raster);
        ctx->OMSetBlendState(g->blend, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->IASetInputLayout(g->layout);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = (UINT)sizeof(FbGpuVertex), offset = 0;
        ID3D11Buffer *vbs[1] = {g->vb};
        ctx->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
        ctx->VSSetShader(g->vs, nullptr, 0);
        ctx->PSSetShader(g->ps, nullptr, 0);
        ctx->GSSetShader(nullptr, 0, 0);
        /* M3.2t: upload the per-draw 3x4 color transform into cbuffer b1. */
        auto set_color_cb = [&](const ColorXf &xf, const ColorPost &post) {
            D3D11_MAPPED_SUBRESOURCE cm = {};
            if (SUCCEEDED(ctx->Map(g->cb_color, 0, D3D11_MAP_WRITE_DISCARD, 0, &cm)) && cm.pData) {
                const float rows[16] = {(float)xf.m[0][0], (float)xf.m[0][1], (float)xf.m[0][2], (float)xf.m[0][3],
                                        (float)xf.m[1][0], (float)xf.m[1][1], (float)xf.m[1][2], (float)xf.m[1][3],
                                        (float)xf.m[2][0], (float)xf.m[2][1], (float)xf.m[2][2], (float)xf.m[2][3],
                                        (float)post.vibrance, (float)post.posterize, (float)post.threshold,
                                        post.bright_pass ? 2.0f : (post.threshold_on ? 1.0f : 0.0f)};
                memcpy(cm.pData, rows, sizeof(rows));
                ctx->Unmap(g->cb_color, 0);
            }
            ID3D11Buffer *cbs[1] = {g->cb_color};
            ctx->PSSetConstantBuffers(1, 1, cbs);
        };
        for (const DrawItem &it : items) {
            if (it.blur) {
                /* Render the layer alone into blur target A (transparent clear), box blur H/V
                 * with ping-pong targets, then composite the final premultiplied texture over
                 * the main target with the normal ONE/INV_SRC_ALPHA blend. */
                if (!fb_gpu_blur_ensure(g, out_w, out_h)) return -5;
                ID3D11RenderTargetView *brt[1] = {g->blur_rtv_a};
                ctx->OMSetRenderTargets(1, brt, nullptr);
                const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                ctx->ClearRenderTargetView(g->blur_rtv_a, zero);
                ctx->OMSetBlendState(g->blend, nullptr, 0xFFFFFFFFu);
                ctx->PSSetShader(g->ps, nullptr, 0);
                ID3D11SamplerState *smp0;
                if (it.wrap) smp0 = it.point ? g->sampler_point_wrap : g->sampler_linear_wrap;
                else smp0 = it.point ? g->sampler_point : g->sampler_linear;
                ctx->PSSetSamplers(0, 1, &smp0);
                ctx->PSSetShaderResources(0, 1, &it.srv);
                ColorPost first_post = it.post;
                if (it.bright_pass) {
                    first_post.bright_pass = true;
                    first_post.threshold = (double)it.bright_threshold;
                    first_post.threshold_on = false;
                }
                set_color_cb(it.xf, first_post);
                ctx->Draw(it.count, it.start);
                ID3D11ShaderResourceView *ns = nullptr;
                ctx->PSSetShaderResources(0, 1, &ns);

                ctx->OMSetBlendState(g->blend_none, nullptr, 0xFFFFFFFFu);
                ID3D11SamplerState *clamp_s = g->sampler_linear;
                bool src_a = true;
                if (it.pixelate) {
                    ctx->PSSetShader(g->ps_pixelate, nullptr, 0);
                    D3D11_MAPPED_SUBRESOURCE cpm = {};
                    if (FAILED(ctx->Map(g->cb_blur, 0, D3D11_MAP_WRITE_DISCARD, 0, &cpm)) || !cpm.pData) return -5;
                    const float pp[4] = {(float)it.px_bx, (float)it.px_by, 0.0f, 0.0f};
                    memcpy(cpm.pData, pp, sizeof(pp));
                    ctx->Unmap(g->cb_blur, 0);
                    ctx->PSSetConstantBuffers(0, 1, &g->cb_blur);
                    ctx->PSSetSamplers(0, 1, &clamp_s);
                    ctx->OMSetRenderTargets(1, &g->blur_rtv_b, nullptr);
                    ID3D11ShaderResourceView *psrv_a = g->blur_srv_a;
                    ctx->PSSetShaderResources(0, 1, &psrv_a);
                    ctx->Draw(6, it.comp);
                    ID3D11ShaderResourceView *ns_px = nullptr;
                    ctx->PSSetShaderResources(0, 1, &ns_px);
                    src_a = false;
                } else if (it.chroma) {
                    ctx->PSSetShader(g->ps_chroma, nullptr, 0);
                    D3D11_MAPPED_SUBRESOURCE ccm = {};
                    if (FAILED(ctx->Map(g->cb_blur, 0, D3D11_MAP_WRITE_DISCARD, 0, &ccm)) || !ccm.pData) return -5;
                    const float cp[4] = {it.chroma_strength, 0.0f, 0.0f, 0.0f};
                    memcpy(ccm.pData, cp, sizeof(cp));
                    ctx->Unmap(g->cb_blur, 0);
                    ctx->PSSetConstantBuffers(0, 1, &g->cb_blur);
                    ctx->PSSetSamplers(0, 1, &clamp_s);
                    ctx->OMSetRenderTargets(1, &g->blur_rtv_b, nullptr);
                    ID3D11ShaderResourceView *csrv_a = g->blur_srv_a;
                    ctx->PSSetShaderResources(0, 1, &csrv_a);
                    ctx->Draw(6, it.comp);
                    ID3D11ShaderResourceView *ns_ch = nullptr;
                    ctx->PSSetShaderResources(0, 1, &ns_ch);
                    src_a = false;
                } else if (it.shader && !it.sh_passes.empty()) {
                    /* M3.4a/c: chain of custom GLSL-subset passes (HLSL compiled per pass). Pass 0
                     * reads the layer render in blur_srv_a; later passes read the previous
                     * pass output; extra sampler2D textures bind at t1..t3. */
                    for (size_t pi = 0; pi < it.sh_passes.size(); pi++) {
                        const ShaderPassLook &pl = it.sh_passes[pi];
                        if (!pl.fx || !pl.fx->valid) return -6;
                        const ShaderFx &pfx = *pl.fx;
                        ID3D11PixelShader *cps = nullptr;
                        auto itps = g->custom_ps.find(&pfx);
                        if (itps == g->custom_ps.end()) {
                            ID3DBlob *cpsb = nullptr, *cerrb = nullptr;
                            HRESULT chr = D3DCompile(pfx.hlsl.data(), pfx.hlsl.size(), "fb_scene_custom_ps",
                                                     nullptr, nullptr, "main", "ps_4_0", 0, 0, &cpsb, &cerrb);
                            if (FAILED(chr) || !cpsb) {
                                fprintf(stderr, "custom shader D3DCompile failed: %.400s\n",
                                        (cerrb && cerrb->GetBufferPointer())
                                            ? (const char *)cerrb->GetBufferPointer()
                                            : "(no message)");
                                if (cerrb) cerrb->Release();
                                return -6;
                            }
                            if (cerrb) cerrb->Release();
                            hr = g->device->CreatePixelShader(cpsb->GetBufferPointer(), cpsb->GetBufferSize(), nullptr,
                                                              &cps);
                            cpsb->Release();
                            if (FAILED(hr) || !cps) return -6;
                            g->custom_ps[&pfx] = cps;
                        } else {
                            cps = itps->second;
                        }
                        ctx->PSSetShader(cps, nullptr, 0);
                        D3D11_MAPPED_SUBRESOURCE scm = {};
                        if (FAILED(ctx->Map(g->cb_shader, 0, D3D11_MAP_WRITE_DISCARD, 0, &scm)) || !scm.pData)
                            return -5;
                        memset(scm.pData, 0, 256);
                        float *ud = reinterpret_cast<float *>(scm.pData);
                        const std::vector<ShaderUniform> &suv =
                            pl.uniforms.empty() ? pfx.uniforms : pl.uniforms;
                        size_t uslot = 0;
                        for (size_t ui = 0; ui < suv.size(); ui++) {
                            const ShaderUniform &u = suv[ui];
                            for (int r = 0; r < u.rows && uslot < 16; r++, uslot++)
                                for (int c = 0; c < u.comps && c < 4; c++)
                                    ud[uslot * 4 + (size_t)c] = u.val[(size_t)r * (size_t)u.comps + (size_t)c];
                        }
                        for (const ShaderArrayUniform &au : pfx.array_uniforms)
                            for (int e = 0; e < au.count && uslot < 16; e++, uslot++)
                                for (int c = 0; c < 4; c++)
                                    ud[uslot * 4 + (size_t)c] = au.data[(size_t)e * 4 + (size_t)c];
                        ctx->Unmap(g->cb_shader, 0);
                        ctx->PSSetConstantBuffers(0, 1, &g->cb_shader);
                        ctx->PSSetSamplers(0, 1, &clamp_s);
                        ID3D11RenderTargetView *dstv = src_a ? g->blur_rtv_b : g->blur_rtv_a;
                        ctx->OMSetRenderTargets(1, &dstv, nullptr);
                        ID3D11ShaderResourceView *tsrvs[4] = {nullptr, nullptr, nullptr, nullptr};
                        tsrvs[0] = src_a ? g->blur_srv_a : g->blur_srv_b;
                        const int nsamp = pfx.prog ? std::min(4, (int)pfx.prog->samplers.size()) : 1;
                        for (int si = 1; si < nsamp; si++) {
                            const std::string &sname = pfx.prog->samplers[(size_t)si];
                            for (const ShaderExtraTex &et : pfx.extra_tex) {
                                if (et.sampler != sname || !et.tex) continue;
                                std::pair<const Texture *, int> key(et.tex.get(), 0);
                                auto sit = g->srvs.find(key);
                                if (sit == g->srvs.end()) {
                                    ID3D11ShaderResourceView *texsrv = nullptr;
                                    Diag udg;
                                    if (fb_gpu_upload_texture(g->device, et.tex->image_rgba(0), et.tex->image_w(0),
                                                              et.tex->image_h(0), &texsrv, "shader texture", udg)) {
                                        g->srvs[key] = texsrv;
                                        sit = g->srvs.find(key);
                                    }
                                }
                                if (sit != g->srvs.end()) tsrvs[si] = sit->second;
                                break;
                            }
                        }
                        ctx->PSSetShaderResources(0, (UINT)std::max(1, nsamp), tsrvs);
                        /* M3.4l: optional custom vertex stage (fullscreen quad transformed by the
                         * pass's vertex shader, compiled vs_4_0; own cbuffer at b0 on the VS slot). */
                        ID3D11VertexShader *cvs = nullptr;
                        if (pfx.vertex && pfx.vertex->valid) {
                            auto itvs = g->custom_vs.find(pfx.vertex.get());
                            if (itvs == g->custom_vs.end()) {
                                ID3DBlob *cvsb = nullptr, *cverrb = nullptr;
                                HRESULT vhr = D3DCompile(pfx.vertex->hlsl.data(), pfx.vertex->hlsl.size(),
                                                         "fb_scene_custom_vs", nullptr, nullptr, "main", "vs_4_0", 0,
                                                         0, &cvsb, &cverrb);
                                if (FAILED(vhr) || !cvsb) {
                                    fprintf(stderr, "custom vertex shader D3DCompile failed: %.400s\n",
                                            (cverrb && cverrb->GetBufferPointer())
                                                ? (const char *)cverrb->GetBufferPointer()
                                                : "(no message)");
                                    if (cverrb) cverrb->Release();
                                    return -6;
                                }
                                if (cverrb) cverrb->Release();
                                vhr = g->device->CreateVertexShader(cvsb->GetBufferPointer(), cvsb->GetBufferSize(),
                                                                    nullptr, &cvs);
                                cvsb->Release();
                                if (FAILED(vhr) || !cvs) return -6;
                                g->custom_vs[pfx.vertex.get()] = cvs;
                            } else {
                                cvs = itvs->second;
                            }
                            ctx->VSSetShader(cvs, nullptr, 0);
                            D3D11_MAPPED_SUBRESOURCE vcm = {};
                            if (FAILED(ctx->Map(g->cb_shader_vs, 0, D3D11_MAP_WRITE_DISCARD, 0, &vcm)) ||
                                !vcm.pData)
                                return -5;
                            memset(vcm.pData, 0, 256);
                            float *vud = reinterpret_cast<float *>(vcm.pData);
                            const std::vector<ShaderUniform> &vuv =
                                pl.vs_uniforms.empty() ? pfx.vertex->uniforms : pl.vs_uniforms;
                            size_t vslot = 0;
                            for (size_t vi = 0; vi < vuv.size(); vi++) {
                                const ShaderUniform &u = vuv[vi];
                                for (int r = 0; r < u.rows && vslot < 16; r++, vslot++)
                                    for (int c = 0; c < u.comps && c < 4; c++)
                                        vud[vslot * 4 + (size_t)c] = u.val[(size_t)r * (size_t)u.comps + (size_t)c];
                            }
                            for (const ShaderArrayUniform &au : pfx.vertex->array_uniforms)
                                for (int e = 0; e < au.count && vslot < 16; e++, vslot++)
                                    for (int c = 0; c < 4; c++)
                                        vud[vslot * 4 + (size_t)c] = au.data[(size_t)e * 4 + (size_t)c];
                            ctx->Unmap(g->cb_shader_vs, 0);
                            ID3D11Buffer *vcbs[1] = {g->cb_shader_vs};
                            ctx->VSSetConstantBuffers(0, 1, vcbs);
                        }
                        {
                            /* M3.4f: clear the destination before each pass so `discard` leaves
                             * transparent pixels (matching the CPU reference evaluator). */
                            const float cz[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                            ctx->ClearRenderTargetView(dstv, cz);
                        }
                        ctx->Draw(6, it.comp);
                        if (cvs) ctx->VSSetShader(g->vs, nullptr, 0);
                        ID3D11ShaderResourceView *nulls[4] = {nullptr, nullptr, nullptr, nullptr};
                        ctx->PSSetShaderResources(0, 4, nulls);
                        src_a = !src_a;
                    }
                } else {
                    ctx->PSSetShader(g->ps_blur, nullptr, 0);
                    ctx->PSSetConstantBuffers(0, 1, &g->cb_blur);
                    ctx->PSSetSamplers(0, 1, &clamp_s);
                    auto blur_pass = [&](float dx, float dy, int radius) -> bool {
                        if (radius <= 0) return true;
                        ID3D11RenderTargetView *dst = src_a ? g->blur_rtv_b : g->blur_rtv_a;
                        ID3D11ShaderResourceView *src = src_a ? g->blur_srv_a : g->blur_srv_b;
                        D3D11_MAPPED_SUBRESOURCE cm = {};
                        HRESULT mhr = ctx->Map(g->cb_blur, 0, D3D11_MAP_WRITE_DISCARD, 0, &cm);
                        if (FAILED(mhr) || !cm.pData) return false;
                        struct {
                            float dx, dy;
                            int radius, pad;
                        } bp = {dx, dy, radius, 0};
                        memcpy(cm.pData, &bp, 16);
                        ctx->Unmap(g->cb_blur, 0);
                        ctx->OMSetRenderTargets(1, &dst, nullptr);
                        ctx->PSSetShaderResources(0, 1, &src);
                        ctx->Draw(6, it.comp);
                        ID3D11ShaderResourceView *ns2 = nullptr;
                        ctx->PSSetShaderResources(0, 1, &ns2);
                        src_a = !src_a;
                        return true;
                    };
                    bool blur_ok;
                    if (it.dir_blur) {
                        blur_ok = it.dir_r > 0 ? blur_pass(it.dir_x, it.dir_y, it.dir_r) : true;
                    } else {
                        blur_ok = blur_pass(1.0f / (float)out_w, 0.0f, it.blur_x) &&
                                  blur_pass(0.0f, 1.0f / (float)out_h, it.blur_y);
                    }
                    if (!blur_ok) return -5;
                }
                ID3D11ShaderResourceView *final_srv = src_a ? g->blur_srv_a : g->blur_srv_b;
                if (it.glow) {
                    /* M3.2x glow: additive blurred copy over the main target, then the sharp layer. */
                    ctx->OMSetRenderTargets(1, rtvs, nullptr);
                    ctx->OMSetBlendState(g->blend_add, nullptr, 0xFFFFFFFFu);
                    ctx->PSSetShader(g->ps, nullptr, 0);
                    ID3D11SamplerState *csm = g->sampler_linear;
                    ctx->PSSetSamplers(0, 1, &csm);
                    ctx->PSSetShaderResources(0, 1, &final_srv);
                    set_color_cb(ColorXf(), ColorPost());
                    ctx->Draw(6, it.comp);
                    ctx->OMSetBlendState(g->blend, nullptr, 0xFFFFFFFFu);
                    ID3D11SamplerState *ismp =
                        it.wrap ? (it.point ? g->sampler_point_wrap : g->sampler_linear_wrap)
                                : (it.point ? g->sampler_point : g->sampler_linear);
                    ctx->PSSetSamplers(0, 1, &ismp);
                    ctx->PSSetShaderResources(0, 1, &it.srv);
                    set_color_cb(it.xf, it.post);
                    ctx->Draw(it.count, it.start);
                    ctx->PSSetShaderResources(0, 1, &ns);
                    continue;
                }
                ctx->OMSetRenderTargets(1, rtvs, nullptr);
                ctx->OMSetBlendState(g->blend, nullptr, 0xFFFFFFFFu);
                ctx->PSSetShader(g->ps, nullptr, 0);
                ctx->PSSetSamplers(0, 1, &clamp_s);
                ctx->PSSetShaderResources(0, 1, &final_srv);
                set_color_cb(ColorXf(), ColorPost()); /* composite passes the already-transformed blurred texture */
                ctx->Draw(6, it.comp);
                ctx->PSSetShaderResources(0, 1, &ns);
                continue;
            }
            ctx->OMSetBlendState(it.blend == 1 ? g->blend_add : g->blend, nullptr, 0xFFFFFFFFu);
            ID3D11SamplerState *smp;
            if (it.wrap) smp = it.point ? g->sampler_point_wrap : g->sampler_linear_wrap;
            else smp = it.point ? g->sampler_point : g->sampler_linear;
            ctx->PSSetSamplers(0, 1, &smp);
            ctx->PSSetShaderResources(0, 1, &it.srv);
            set_color_cb(it.xf, it.post);
            ctx->Draw(it.count, it.start);
        }
        ID3D11ShaderResourceView *null_srv = nullptr;
        ctx->PSSetShaderResources(0, 1, &null_srv);
        return 0;
    } catch (const std::bad_alloc &) {
        return -4;
    } catch (...) {
        return -4;
    }
}

extern "C" void fb_win_scene_gpu_release(FbScene *scene) {
    if (!scene || !scene->gpu) return;
    fb_gpu_destroy(scene->gpu);
    scene->gpu = nullptr;
}

extern "C" int32_t fb_win_scene_gpu_selftest(const uint8_t *project_dir, size_t dir_len) {
    if (!project_dir || dir_len == 0) return -1;
    FbScene *scene = nullptr;
    if (fb_win_scene_open(project_dir, dir_len, &scene, nullptr, 0) != 0 || !scene) return -2;
    /* M3.2m: feed a deterministic 100 Hz stereo tone so audio-reactive scripts (audio.bass/level)
     * participate in the GPU-vs-CPU comparison. */
    {
        std::vector<float> pcm((size_t)4096 * 2);
        for (int f = 0; f < 4096; f++) {
            const float s = (float)(0.5 * std::sin(2.0 * 3.14159265358979323846 * 100.0 * (double)f / 48000.0));
            pcm[(size_t)f * 2] = s;
            pcm[(size_t)f * 2 + 1] = s;
        }
        fb_win_scene_audio_feed(scene, pcm.data(), 4096, 2, 48000);
    }

    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    D3D_FEATURE_LEVEL fl = (D3D_FEATURE_LEVEL)0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr) || !dev || !ctx) {
        if (dev) { dev->Release(); dev = nullptr; }
        if (ctx) { ctx->Release(); ctx = nullptr; }
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &dev, &fl, &ctx);
    }
    if (FAILED(hr) || !dev || !ctx) {
        if (dev) dev->Release();
        if (ctx) ctx->Release();
        fb_win_scene_close(scene);
        return -3;
    }

    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    int32_t result = 0;
    do {
        if (fb_win_scene_gpu_prepare(scene, dev, ctx, nullptr, 0) != 0) { result = -4; break; }
        /* idempotent for the same device */
        if (fb_win_scene_gpu_prepare(scene, dev, ctx, nullptr, 0) != 0) { result = -4; break; }
        const int W = 256, H = 144;
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = W;
        td.Height = H;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        hr = dev->CreateTexture2D(&td, nullptr, &target);
        if (FAILED(hr) || !target) { result = -5; break; }
        hr = dev->CreateRenderTargetView(target, nullptr, &rtv);
        if (FAILED(hr) || !rtv) { result = -5; break; }
        D3D11_TEXTURE2D_DESC sdesc = td;
        sdesc.Usage = D3D11_USAGE_STAGING;
        sdesc.BindFlags = 0;
        sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = dev->CreateTexture2D(&sdesc, nullptr, &staging);
        if (FAILED(hr) || !staging) { result = -5; break; }

        std::vector<uint8_t> cpu((size_t)W * (size_t)H * 4);
        const double cursors[2][2] = {{0.0, 0.0}, {0.5, -0.5}};
        /* M3.1b: compare GPU vs CPU across scene times (animated timelines + sprite frames)
         * and cursor positions; a static fixture still exercises all passes at t=0. */
        const double times[4] = {0.0, 0.25, 0.6, 1.3};
        for (int pass = 0; pass < 8 && result == 0; pass++) {
            const double cx = cursors[pass % 2][0], cy = cursors[pass % 2][1];
            const double tm = times[pass / 2];
            fb_win_scene_set_time(scene, tm);
            if (fb_win_scene_gpu_draw(scene, ctx, rtv, W, H, cx, cy) != 0) {
                result = -6 - pass;
                break;
            }
            ctx->CopyResource(staging, target);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(hr) || !mapped.pData) {
                result = -20;
                break;
            }
            if (fb_win_scene_compose(scene, cx, cy, cpu.data(), W, H) != 0) {
                ctx->Unmap(staging, 0);
                result = -21;
                break;
            }
            size_t bad = 0;
            int max_diff = 0;
            bool ok = fb_gpu_compare(reinterpret_cast<const uint8_t *>(mapped.pData), mapped.RowPitch, cpu.data(), W, H,
                                     &bad, &max_diff);
            ctx->Unmap(staging, 0);
            if (!ok) {
                fprintf(stderr,
                        "fb_win_scene_gpu_selftest: t=%.2f cursor (%.2f,%.2f): %zu/%d pixels exceed tolerance (max diff %d)\n",
                        tm, cx, cy, bad, W * H, max_diff);
                result = -30 - pass;
                break;
            }
        }
        /* M3.3b: GPU-vs-CPU comparison with cursor input + 256x144 view (engine.screenResolution,
         * input.cursorWorldPosition/cursorScreenPosition, cursorLeftDown and value.x/.y). */
        if (result == 0) {
            const char *idir = "tests/fixtures/we-input";
            FbScene *in_scene = nullptr;
            if (fb_win_scene_open((const uint8_t *)idir, strlen(idir), &in_scene, nullptr, 0) != 0 || !in_scene) {
                result = -31;
            } else {
                if (fb_win_scene_gpu_prepare(in_scene, dev, ctx, nullptr, 0) != 0) {
                    result = -32;
                } else {
                    fb_win_scene_set_time(in_scene, 0.0);
                    fb_win_scene_set_input(in_scene, 100.0, 60.0, 1);
                    if (fb_win_scene_gpu_draw(in_scene, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -33;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mapped = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
                        if (FAILED(hr) || !mapped.pData) {
                            result = -34;
                        } else {
                            if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -35;
                            } else {
                                size_t bad = 0;
                                int max_diff = 0;
                                bool ok = fb_gpu_compare(reinterpret_cast<const uint8_t *>(mapped.pData),
                                                         mapped.RowPitch, cpu.data(), W, H, &bad, &max_diff);
                                if (!ok) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-input cursor: %zu/%d pixels exceed "
                                            "tolerance (max diff %d)\n",
                                            bad, W * H, max_diff);
                                    result = -36;
                                } else {
                                    /* The lifecycle-driven `events` layer (init + applyUserProperties)
                                     * must be visible at world (56,8) -> pixel (224,112) on both paths. */
                                    const uint8_t *grow =
                                        reinterpret_cast<const uint8_t *>(mapped.pData) + (size_t)112 * mapped.RowPitch;
                                    const uint8_t *crow = cpu.data() + (size_t)112 * (size_t)W * 4;
                                    /* GPU staging is RGBA (B at +2), the CPU compose buffer is BGRA (B at +0). */
                                    if (grow[224 * 4 + 2] < 230 || grow[224 * 4 + 0] > 40 ||
                                        crow[224 * 4 + 0] < 230 || crow[224 * 4 + 2] > 40) {
                                        fprintf(stderr, "gpu_selftest events pixel: gpu=(%d,%d,%d,%d) cpu=(%d,%d,%d,%d)\n",
                                                grow[224 * 4 + 0], grow[224 * 4 + 1], grow[224 * 4 + 2],
                                                grow[224 * 4 + 3], crow[224 * 4 + 0], crow[224 * 4 + 1],
                                                crow[224 * 4 + 2], crow[224 * 4 + 3]);
                                        result = -37;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                            /* M3.3d: cursor events (cursorDown/cursorUp/cursorClick) + cursorClick
                             * moving the `events` layer from world (56,8) to (52,12); then compare
                             * GPU vs CPU in the steady post-click state. */
                            if (result == 0) {
                                fb_win_scene_set_input(in_scene, 224.0, 112.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -38;
                            }
                            if (result == 0) {
                                fb_win_scene_set_input(in_scene, 224.0, 112.0, 1);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -38;
                            }
                            if (result == 0) {
                                fb_win_scene_set_input(in_scene, 224.0, 112.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -38;
                            }
                            if (result == 0) {
                                if (fb_win_scene_gpu_draw(in_scene, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                                    result = -39;
                                } else {
                                    ctx->CopyResource(staging, target);
                                    D3D11_MAPPED_SUBRESOURCE m2 = {};
                                    hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m2);
                                    if (FAILED(hr) || !m2.pData) {
                                        result = -40;
                                    } else {
                                        if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                            result = -41;
                                        } else {
                                            size_t bad2 = 0;
                                            int md2 = 0;
                                            if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m2.pData),
                                                                m2.RowPitch, cpu.data(), W, H, &bad2, &md2)) {
                                                fprintf(stderr,
                                                        "fb_win_scene_gpu_selftest: we-input cursor events: "
                                                        "%zu/%d pixels exceed tolerance (max diff %d)\n",
                                                        bad2, W * H, md2);
                                                result = -42;
                                            } else {
                                                /* Blue layer now at world (52,12) -> pixel (208,96); old
                                                 * spot (224,112) is background (B ~ 76). GPU staging is
                                                 * RGBA (B +2), CPU buffer BGRA (B +0). */
                                                const uint8_t *gr2 = reinterpret_cast<const uint8_t *>(m2.pData) +
                                                                     (size_t)96 * m2.RowPitch;
                                                const uint8_t *cr2 = cpu.data() + (size_t)96 * (size_t)W * 4;
                                                const uint8_t *gold = reinterpret_cast<const uint8_t *>(m2.pData) +
                                                                      (size_t)112 * m2.RowPitch;
                                                if (gr2[208 * 4 + 2] < 230 || cr2[208 * 4 + 0] < 230 ||
                                                    cr2[208 * 4 + 2] > 40 || gold[224 * 4 + 2] > 150) {
                                                    fprintf(stderr,
                                                            "gpu_selftest cursor events pixel: new gpu B=%d R=%d cpu "
                                                            "B=%d R=%d old gpu B=%d\n",
                                                            gr2[208 * 4 + 2], gr2[208 * 4 + 0], cr2[208 * 4 + 0],
                                                            cr2[208 * 4 + 2], gold[224 * 4 + 2]);
                                                    result = -43;
                                                }
                                            }
                                        }
                                        ctx->Unmap(staging, 0);
                                    }
                                }
                            }
                            if (result == 0) {
                                /* M3.3e: hover events on we-input's `hover` layer (world 8,28 ->
                                 * pixel 32,32). Reset cursor, enter, move inside, compare. */
                                fb_win_scene_set_input(in_scene, 0.0, 0.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -44;
                            }
                            if (result == 0) {
                                fb_win_scene_set_input(in_scene, 32.0, 32.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -44;
                            }
                            if (result == 0) {
                                fb_win_scene_set_input(in_scene, 28.0, 32.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) result = -44;
                            }
                            if (result == 0) {
                                if (fb_win_scene_gpu_draw(in_scene, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                                    result = -44;
                                } else {
                                    ctx->CopyResource(staging, target);
                                    D3D11_MAPPED_SUBRESOURCE m3 = {};
                                    hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m3);
                                    if (FAILED(hr) || !m3.pData) {
                                        result = -44;
                                    } else {
                                        if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                            result = -44;
                                        } else {
                                            size_t bad3 = 0;
                                            int md3 = 0;
                                            if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m3.pData),
                                                                m3.RowPitch, cpu.data(), W, H, &bad3, &md3)) {
                                                fprintf(stderr,
                                                        "fb_win_scene_gpu_selftest: we-input hover: %zu/%d pixels "
                                                        "exceed tolerance (max diff %d)\n",
                                                        bad3, W * H, md3);
                                                result = -45;
                                            } else {
                                                /* enter=1, moves=2 -> [0.1, 0, 0.1]: R~26 G0 B~26.
                                                 * GPU staging RGBA, CPU buffer BGRA. */
                                                const uint8_t *gh = reinterpret_cast<const uint8_t *>(m3.pData) +
                                                                    (size_t)32 * m3.RowPitch;
                                                const uint8_t *ch = cpu.data() + (size_t)32 * (size_t)W * 4;
                                                if (gh[32 * 4 + 0] < 23 || gh[32 * 4 + 0] > 28 || gh[32 * 4 + 1] > 3 ||
                                                    gh[32 * 4 + 2] < 23 || gh[32 * 4 + 2] > 28 ||
                                                    ch[32 * 4 + 2] < 23 || ch[32 * 4 + 2] > 28 || ch[32 * 4 + 1] > 3 ||
                                                    ch[32 * 4 + 0] < 23 || ch[32 * 4 + 0] > 28) {
                                                    result = -46;
                                                }
                                            }
                                        }
                                        ctx->Unmap(staging, 0);
                                    }
                                }
                            }
                            if (result == 0) {
                                /* leave the hover layer: two composes so update reflects leave=1 ->
                                 * [0.1, 0.1, 0.1] => R/G/B ~26. */
                                fb_win_scene_set_input(in_scene, 16.0, 16.0, 0);
                                if (fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0 ||
                                    fb_win_scene_compose(in_scene, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                    result = -47;
                                } else {
                                    const uint8_t *ch = cpu.data() + (size_t)32 * (size_t)W * 4;
                                    if (ch[32 * 4 + 0] < 23 || ch[32 * 4 + 0] > 28 || ch[32 * 4 + 1] < 23 ||
                                        ch[32 * 4 + 1] > 28 || ch[32 * 4 + 2] < 23 || ch[32 * 4 + 2] > 28) {
                                        result = -48;
                                    }
                                }
                            }
                        }
                    }
                }
                fb_win_scene_gpu_release(in_scene);
                fb_win_scene_close(in_scene);
            }
        }
        /* M3.4a: custom GLSL-subset shader effects GPU (translated HLSL compiled by D3DCompile)
         * vs CPU reference evaluator at 256x144. */
        if (result == 0) {
            const char *gdir = "tests/fixtures/we-glslfx";
            FbScene *gs = nullptr;
            if (fb_win_scene_open((const uint8_t *)gdir, strlen(gdir), &gs, nullptr, 0) != 0 || !gs) {
                result = -49;
            } else {
                if (fb_win_scene_gpu_prepare(gs, dev, ctx, nullptr, 0) != 0) {
                    result = -49;
                } else {
                    fb_win_scene_set_time(gs, 0.0);
                    if (fb_win_scene_gpu_draw(gs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -50;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m4 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m4);
                        if (FAILED(hr) || !m4.pData) {
                            result = -50;
                        } else {
                            if (fb_win_scene_compose(gs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -51;
                            } else {
                                size_t bad4 = 0;
                                int md4 = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m4.pData), m4.RowPitch,
                                                    cpu.data(), W, H, &bad4, &md4)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-glslfx: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            bad4, W * H, md4);
                                    result = -52;
                                } else {
                                    /* layer one at world (16,18) -> pixel (64,72): GPU RGBA vs CPU BGRA,
                                     * expected ~(146,155,111). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(m4.pData) + (size_t)72 * m4.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 6 && v <= e + 6; };
                                    if (!close_to(gr[64 * 4 + 0], 146) || !close_to(gr[64 * 4 + 1], 155) ||
                                        !close_to(gr[64 * 4 + 2], 111) || !close_to(crr[64 * 4 + 2], 146) ||
                                        !close_to(crr[64 * 4 + 1], 155) || !close_to(crr[64 * 4 + 0], 111)) {
                                        fprintf(stderr, "gpu_selftest glslfx pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[64 * 4 + 0], gr[64 * 4 + 1], gr[64 * 4 + 2], crr[64 * 4 + 2],
                                                crr[64 * 4 + 1], crr[64 * 4 + 0]);
                                        result = -53;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(gs);
                fb_win_scene_close(gs);
            }
        }
        /* M3.4b: animated / scripted custom-shader uniforms GPU vs CPU at 256x144 across time. */
        if (result == 0) {
            const char *adir = "tests/fixtures/we-shaderanim";
            FbScene *as = nullptr;
            if (fb_win_scene_open((const uint8_t *)adir, strlen(adir), &as, nullptr, 0) != 0 || !as) {
                result = -54;
            } else {
                if (fb_win_scene_gpu_prepare(as, dev, ctx, nullptr, 0) != 0) {
                    result = -54;
                } else {
                    const double atime[3] = {0.0, 0.5, 1.0};
                    const int aexp[3][3] = {{89, 115, 57}, {127, 132, 96}, {162, 162, 162}};
                    for (int k = 0; k < 3 && result == 0; k++) {
                        fb_win_scene_set_time(as, atime[k]);
                        if (fb_win_scene_gpu_draw(as, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                            result = -55;
                            break;
                        }
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m5 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m5);
                        if (FAILED(hr) || !m5.pData) {
                            result = -55;
                            break;
                        }
                        if (fb_win_scene_compose(as, 0.0, 0.0, cpu.data(), W, H) != 0) {
                            result = -56;
                        } else {
                            size_t bad5 = 0;
                            int md5 = 0;
                            if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m5.pData), m5.RowPitch, cpu.data(),
                                                W, H, &bad5, &md5)) {
                                fprintf(stderr,
                                        "fb_win_scene_gpu_selftest: we-shaderanim t=%.1f: %zu/%d pixels exceed "
                                        "tolerance (max diff %d)\n",
                                        atime[k], bad5, W * H, md5);
                                {
                                    const uint8_t *g0 =
                                        reinterpret_cast<const uint8_t *>(m5.pData) + (size_t)72 * m5.RowPitch;
                                    const uint8_t *c0 = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    const uint8_t *gb = reinterpret_cast<const uint8_t *>(m5.pData) + (size_t)5 * m5.RowPitch;
                                    const uint8_t *cb = cpu.data() + (size_t)5 * (size_t)W * 4;
                                    fprintf(stderr, "  gpu layer=(%d,%d,%d) cpu layer=(%d,%d,%d) gpu bg=(%d,%d,%d) cpu bg=(%d,%d,%d)\n",
                                            g0[64 * 4 + 0], g0[64 * 4 + 1], g0[64 * 4 + 2], c0[64 * 4 + 2], c0[64 * 4 + 1],
                                            c0[64 * 4 + 0], gb[5 * 4 + 0], gb[5 * 4 + 1], gb[5 * 4 + 2], cb[5 * 4 + 2],
                                            cb[5 * 4 + 1], cb[5 * 4 + 0]);
                                }
                                result = -57;
                            } else {
                                const uint8_t *gr =
                                    reinterpret_cast<const uint8_t *>(m5.pData) + (size_t)72 * m5.RowPitch;
                                const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                auto close_to = [](int v, int e) { return v >= e - 6 && v <= e + 6; };
                                if (!close_to(gr[64 * 4 + 0], aexp[k][0]) || !close_to(gr[64 * 4 + 1], aexp[k][1]) ||
                                    !close_to(gr[64 * 4 + 2], aexp[k][2]) || !close_to(crr[64 * 4 + 2], aexp[k][0]) ||
                                    !close_to(crr[64 * 4 + 1], aexp[k][1]) || !close_to(crr[64 * 4 + 0], aexp[k][2])) {
                                    fprintf(stderr,
                                            "gpu_selftest shaderanim t=%.1f: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n", atime[k],
                                            gr[64 * 4 + 0], gr[64 * 4 + 1], gr[64 * 4 + 2], crr[64 * 4 + 2],
                                            crr[64 * 4 + 1], crr[64 * 4 + 0]);
                                    result = -58;
                                }
                            }
                        }
                        ctx->Unmap(staging, 0);
                    }
                }
                fb_win_scene_gpu_release(as);
                fb_win_scene_close(as);
            }
        }
        /* M3.4c: multi-pass custom shader chain + extra mask texture GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *cdir = "tests/fixtures/we-shaderchain";
            FbScene *cs = nullptr;
            if (fb_win_scene_open((const uint8_t *)cdir, strlen(cdir), &cs, nullptr, 0) != 0 || !cs) {
                result = -59;
            } else {
                if (fb_win_scene_gpu_prepare(cs, dev, ctx, nullptr, 0) != 0) {
                    result = -59;
                } else {
                    fb_win_scene_set_time(cs, 0.0);
                    if (fb_win_scene_gpu_draw(cs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -60;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m6 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m6);
                        if (FAILED(hr) || !m6.pData) {
                            result = -60;
                        } else {
                            if (fb_win_scene_compose(cs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -61;
                            } else {
                                size_t bad6 = 0;
                                int md6 = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m6.pData), m6.RowPitch,
                                                    cpu.data(), W, H, &bad6, &md6)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderchain: %zu/%d pixels exceed "
                                            "tolerance (max diff %d)\n",
                                            bad6, W * H, md6);
                                    result = -62;
                                } else {
                                    /* chain layer world (32,18) -> pixel (128,72): ~(191,142,71). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(m6.pData) + (size_t)72 * m6.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 6 && v <= e + 6; };
                                    if (!close_to(gr[128 * 4 + 0], 191) || !close_to(gr[128 * 4 + 1], 142) ||
                                        !close_to(gr[128 * 4 + 2], 71) || !close_to(crr[128 * 4 + 2], 191) ||
                                        !close_to(crr[128 * 4 + 1], 142) || !close_to(crr[128 * 4 + 0], 71)) {
                                        fprintf(stderr, "gpu_selftest shaderchain pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0]);
                                        result = -63;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(cs);
                fb_win_scene_close(cs);
            }
        }
        /* M3.4d: MP4 video texture GPU (UpdateSubresource per decoded frame) vs CPU at 256x144. */
        if (result == 0) {
            const char *vdir = "tests/fixtures/we-video";
            FbScene *vs = nullptr;
            if (fb_win_scene_open((const uint8_t *)vdir, strlen(vdir), &vs, nullptr, 0) != 0 || !vs) {
                result = -64;
            } else {
                if (fb_win_scene_gpu_prepare(vs, dev, ctx, nullptr, 0) != 0) {
                    result = -64;
                } else {
                    const double vtime[5] = {0.05, 0.35, 0.65, 0.95, 1.25};
                    const int vexp[5][3] = {{255, 0, 2}, {2, 254, 3}, {0, 0, 255}, {255, 254, 5}, {255, 0, 2}};
                    for (int k = 0; k < 5 && result == 0; k++) {
                        fb_win_scene_set_time(vs, vtime[k]);
                        if (fb_win_scene_gpu_draw(vs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                            result = -65;
                            break;
                        }
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m7 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m7);
                        if (FAILED(hr) || !m7.pData) {
                            result = -65;
                            break;
                        }
                        if (fb_win_scene_compose(vs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                            result = -66;
                        } else {
                            size_t bad7 = 0;
                            int md7 = 0;
                            if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m7.pData), m7.RowPitch, cpu.data(),
                                                W, H, &bad7, &md7)) {
                                fprintf(stderr,
                                        "fb_win_scene_gpu_selftest: we-video t=%.2f: %zu/%d pixels exceed tolerance "
                                        "(max diff %d)\n",
                                        vtime[k], bad7, W * H, md7);
                                result = -67;
                            } else {
                                /* layer world (32,18) -> pixel (128,72); GPU staging RGBA, CPU BGRA. */
                                const uint8_t *gr =
                                    reinterpret_cast<const uint8_t *>(m7.pData) + (size_t)72 * m7.RowPitch;
                                const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                auto close_to = [](int v, int e) { return v >= e - 14 && v <= e + 14; };
                                if (!close_to(gr[128 * 4 + 0], vexp[k][0]) || !close_to(gr[128 * 4 + 1], vexp[k][1]) ||
                                    !close_to(gr[128 * 4 + 2], vexp[k][2]) || !close_to(crr[128 * 4 + 2], vexp[k][0]) ||
                                    !close_to(crr[128 * 4 + 1], vexp[k][1]) || !close_to(crr[128 * 4 + 0], vexp[k][2])) {
                                    fprintf(stderr, "gpu_selftest video t=%.2f: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                            vtime[k], gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2],
                                            crr[128 * 4 + 2], crr[128 * 4 + 1], crr[128 * 4 + 0]);
                                    result = -68;
                                }
                            }
                        }
                        ctx->Unmap(staging, 0);
                    }
                }
                fb_win_scene_gpu_release(vs);
                fb_win_scene_close(vs);
            }
        }
        /* M3.3i: engine.animate tweens GPU vs CPU at 256x144 across t=0/0.25/0.5/1.0. */
        if (result == 0) {
            const char *ndir = "tests/fixtures/we-animate";
            FbScene *ns = nullptr;
            if (fb_win_scene_open((const uint8_t *)ndir, strlen(ndir), &ns, nullptr, 0) != 0 || !ns) {
                result = -69;
            } else {
                if (fb_win_scene_gpu_prepare(ns, dev, ctx, nullptr, 0) != 0) {
                    result = -69;
                } else {
                    const double ntime[4] = {0.0, 0.25, 0.5, 1.0};
                    for (int k = 0; k < 4 && result == 0; k++) {
                        fb_win_scene_set_time(ns, ntime[k]);
                        if (fb_win_scene_gpu_draw(ns, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                            result = -70;
                            break;
                        }
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m8 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m8);
                        if (FAILED(hr) || !m8.pData) {
                            result = -70;
                            break;
                        }
                        if (fb_win_scene_compose(ns, 0.0, 0.0, cpu.data(), W, H) != 0) {
                            result = -71;
                        } else {
                            size_t bad8 = 0;
                            int md8 = 0;
                            if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m8.pData), m8.RowPitch, cpu.data(),
                                                W, H, &bad8, &md8)) {
                                fprintf(stderr,
                                        "fb_win_scene_gpu_selftest: we-animate t=%.2f: %zu/%d pixels exceed tolerance "
                                        "(max diff %d)\n",
                                        ntime[k], bad8, W * H, md8);
                                result = -72;
                            } else {
                                auto px_ok = [&](int x, int y, const int *exp, int tol) {
                                    const uint8_t *gr = reinterpret_cast<const uint8_t *>(m8.pData) +
                                                        (size_t)y * m8.RowPitch + (size_t)x * 4;
                                    const uint8_t *cr = cpu.data() + ((size_t)y * (size_t)W + (size_t)x) * 4;
                                    return std::abs((int)gr[0] - exp[0]) <= tol && std::abs((int)gr[1] - exp[1]) <= tol &&
                                           std::abs((int)gr[2] - exp[2]) <= tol &&
                                           std::abs((int)cr[2] - exp[0]) <= tol && std::abs((int)cr[1] - exp[1]) <= tol &&
                                           std::abs((int)cr[0] - exp[2]) <= tol;
                                };
                                bool ok = true;
                                if (k == 2) {
                                    const int efade[3] = {115, 102, 89}; /* fade alpha 0.5 */
                                    ok = px_ok(48, 72, efade, 8);
                                } else if (k == 3) {
                                    const int eslide[3] = {51, 204, 76}; /* slide x=56 */
                                    const int eflag[3] = {255, 153, 51}; /* onComplete + cancelled */
                                    ok = px_ok(224, 104, eslide, 8) && px_ok(224, 24, eflag, 8);
                                }
                                if (!ok) result = -73;
                            }
                        }
                        ctx->Unmap(staging, 0);
                    }
                }
                fb_win_scene_gpu_release(ns);
                fb_win_scene_close(ns);
            }
        }
        /* M3.3j: SceneScript ES library (arrays/strings/JSON) GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *esdir = "tests/fixtures/we-es";
            FbScene *es = nullptr;
            if (fb_win_scene_open((const uint8_t *)esdir, strlen(esdir), &es, nullptr, 0) != 0 || !es) {
                result = -74;
            } else {
                if (fb_win_scene_gpu_prepare(es, dev, ctx, nullptr, 0) != 0) {
                    result = -74;
                } else {
                    fb_win_scene_set_time(es, 0.0);
                    if (fb_win_scene_gpu_draw(es, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -75;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE m9 = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m9);
                        if (FAILED(hr) || !m9.pData) {
                            result = -75;
                        } else {
                            if (fb_win_scene_compose(es, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -76;
                            } else {
                                size_t bad9 = 0;
                                int md9 = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(m9.pData), m9.RowPitch,
                                                    cpu.data(), W, H, &bad9, &md9)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-es: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            bad9, W * H, md9);
                                    result = -77;
                                } else {
                                    /* layers world (10,18)/(30,18)/(50,18) -> pixels (40,72)/(120,72)/(200,72). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(m9.pData) + (size_t)72 * m9.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 6 && v <= e + 6; };
                                    auto ok = [&](int px, int R, int G, int B) {
                                        return close_to(gr[px * 4 + 0], R) && close_to(gr[px * 4 + 1], G) &&
                                               close_to(gr[px * 4 + 2], B) && close_to(crr[px * 4 + 2], R) &&
                                               close_to(crr[px * 4 + 1], G) && close_to(crr[px * 4 + 0], B);
                                    };
                                    if (!ok(40, 136, 128, 128) || !ok(120, 128, 204, 76) || !ok(200, 102, 153, 51)) {
                                        result = -78;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(es);
                fb_win_scene_close(es);
            }
        }
        /* M3.4e: shader loops + local arrays GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *ldir = "tests/fixtures/we-shaderloop";
            FbScene *ls = nullptr;
            if (fb_win_scene_open((const uint8_t *)ldir, strlen(ldir), &ls, nullptr, 0) != 0 || !ls) {
                result = -79;
            } else {
                if (fb_win_scene_gpu_prepare(ls, dev, ctx, nullptr, 0) != 0) {
                    result = -79;
                } else {
                    fb_win_scene_set_time(ls, 0.0);
                    if (fb_win_scene_gpu_draw(ls, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -80;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mA = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mA);
                        if (FAILED(hr) || !mA.pData) {
                            result = -80;
                        } else {
                            if (fb_win_scene_compose(ls, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -81;
                            } else {
                                size_t badA = 0;
                                int mdA = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mA.pData), mA.RowPitch,
                                                    cpu.data(), W, H, &badA, &mdA)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderloop: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badA, W * H, mdA);
                                    result = -82;
                                } else {
                                    /* pixels: center world (32,18)->(128,72) = (204,102,51);
                                     * right-edge world (35,18)->(140,72) = (153,76,38). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mA.pData) + (size_t)72 * mA.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    auto ok = [&](int px, int R, int G, int B) {
                                        return close_to(gr[px * 4 + 0], R) && close_to(gr[px * 4 + 1], G) &&
                                               close_to(gr[px * 4 + 2], B) && close_to(crr[px * 4 + 2], R) &&
                                               close_to(crr[px * 4 + 1], G) && close_to(crr[px * 4 + 0], B);
                                    };
                                    if (!ok(128, 204, 102, 51) || !ok(140, 153, 76, 38)) result = -83;
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(ls);
                fb_win_scene_close(ls);
            }
        }
        /* M3.4f: shader discard/while/break/continue + gl_FragCoord GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *fdir = "tests/fixtures/we-shaderflow";
            FbScene *fs = nullptr;
            if (fb_win_scene_open((const uint8_t *)fdir, strlen(fdir), &fs, nullptr, 0) != 0 || !fs) {
                result = -84;
            } else {
                if (fb_win_scene_gpu_prepare(fs, dev, ctx, nullptr, 0) != 0) {
                    result = -84;
                } else {
                    fb_win_scene_set_time(fs, 0.0);
                    if (fb_win_scene_gpu_draw(fs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -85;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mB = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mB);
                        if (FAILED(hr) || !mB.pData) {
                            result = -85;
                        } else {
                            if (fb_win_scene_compose(fs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -86;
                            } else {
                                size_t badB = 0;
                                int mdB = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mB.pData), mB.RowPitch,
                                                    cpu.data(), W, H, &badB, &mdB)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderflow: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badB, W * H, mdB);
                                    result = -87;
                                } else {
                                    /* 256x144: layer px 8..248; cutoff x<32 discarded.
                                     * (192,72) kept -> (153,76,38); (16,72) discarded -> (25,51,76). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mB.pData) + (size_t)72 * mB.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    auto ok = [&](int px, int R, int G, int B) {
                                        return close_to(gr[px * 4 + 0], R) && close_to(gr[px * 4 + 1], G) &&
                                               close_to(gr[px * 4 + 2], B) && close_to(crr[px * 4 + 2], R) &&
                                               close_to(crr[px * 4 + 1], G) && close_to(crr[px * 4 + 0], B);
                                    };
                                    if (!ok(192, 153, 76, 38) || !ok(16, 25, 51, 76)) result = -88;
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(fs);
                fb_win_scene_close(fs);
            }
        }
        /* M3.4g: uniform arrays + math builtins GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *bedir = "tests/fixtures/we-shaderlib";
            FbScene *bs = nullptr;
            if (fb_win_scene_open((const uint8_t *)bedir, strlen(bedir), &bs, nullptr, 0) != 0 || !bs) {
                result = -89;
            } else {
                if (fb_win_scene_gpu_prepare(bs, dev, ctx, nullptr, 0) != 0) {
                    result = -89;
                } else {
                    fb_win_scene_set_time(bs, 0.0);
                    if (fb_win_scene_gpu_draw(bs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -90;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mC = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mC);
                        if (FAILED(hr) || !mC.pData) {
                            result = -90;
                        } else {
                            if (fb_win_scene_compose(bs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -91;
                            } else {
                                size_t badC = 0;
                                int mdC = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mC.pData), mC.RowPitch,
                                                    cpu.data(), W, H, &badC, &mdC)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderlib: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badC, W * H, mdC);
                                    result = -92;
                                } else {
                                    /* layer world (32,18) -> pixel (128,72): expected (143,107,71). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mC.pData) + (size_t)72 * mC.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[128 * 4 + 0], 143) || !close_to(gr[128 * 4 + 1], 107) ||
                                        !close_to(gr[128 * 4 + 2], 71) || !close_to(crr[128 * 4 + 2], 143) ||
                                        !close_to(crr[128 * 4 + 1], 107) || !close_to(crr[128 * 4 + 0], 71)) {
                                        fprintf(stderr, "gpu_selftest shaderlib pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0]);
                                        result = -93;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(bs);
                fb_win_scene_close(bs);
            }
        }
        /* M3.4h: mat2 matrix ops GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *madir = "tests/fixtures/we-shadermat";
            FbScene *ms = nullptr;
            if (fb_win_scene_open((const uint8_t *)madir, strlen(madir), &ms, nullptr, 0) != 0 || !ms) {
                result = -94;
            } else {
                if (fb_win_scene_gpu_prepare(ms, dev, ctx, nullptr, 0) != 0) {
                    result = -95;
                } else {
                    fb_win_scene_set_time(ms, 0.0);
                    if (fb_win_scene_gpu_draw(ms, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -96;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mD = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mD);
                        if (FAILED(hr) || !mD.pData) {
                            result = -96;
                        } else {
                            if (fb_win_scene_compose(ms, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -97;
                            } else {
                                size_t badD = 0;
                                int mdD = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mD.pData), mD.RowPitch,
                                                    cpu.data(), W, H, &badD, &mdD)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shadermat: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badD, W * H, mdD);
                                    result = -97;
                                } else {
                                    /* layer world (32,18) 8x8 -> pixel (128,72) inside: expected (115,57,29). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mD.pData) + (size_t)72 * mD.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[128 * 4 + 0], 115) || !close_to(gr[128 * 4 + 1], 57) ||
                                        !close_to(gr[128 * 4 + 2], 29) || !close_to(crr[128 * 4 + 2], 115) ||
                                        !close_to(crr[128 * 4 + 1], 57) || !close_to(crr[128 * 4 + 0], 29)) {
                                        fprintf(stderr, "gpu_selftest shadermat pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0]);
                                        result = -98;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(ms);
                fb_win_scene_close(ms);
            }
        }
        /* M3.4i: mat3/mat4 + matrix uniforms GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *xfdir = "tests/fixtures/we-shaderxform";
            FbScene *xs = nullptr;
            if (fb_win_scene_open((const uint8_t *)xfdir, strlen(xfdir), &xs, nullptr, 0) != 0 || !xs) {
                result = -99;
            } else {
                if (fb_win_scene_gpu_prepare(xs, dev, ctx, nullptr, 0) != 0) {
                    result = -99;
                } else {
                    fb_win_scene_set_time(xs, 0.0);
                    if (fb_win_scene_gpu_draw(xs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -100;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mE = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mE);
                        if (FAILED(hr) || !mE.pData) {
                            result = -100;
                        } else {
                            if (fb_win_scene_compose(xs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -101;
                            } else {
                                size_t badE = 0;
                                int mdE = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mE.pData), mE.RowPitch,
                                                    cpu.data(), W, H, &badE, &mdE)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderxform: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badE, W * H, mdE);
                                    result = -101;
                                } else {
                                    /* layer world (32,18) 8x8 -> pixel (128,72); sample (136,80): (192,85,43). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mE.pData) + (size_t)80 * mE.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)80 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 9 && v <= e + 9; };
                                    if (!close_to(gr[136 * 4 + 0], 192) || !close_to(gr[136 * 4 + 1], 85) ||
                                        !close_to(gr[136 * 4 + 2], 43) || !close_to(crr[136 * 4 + 2], 192) ||
                                        !close_to(crr[136 * 4 + 1], 85) || !close_to(crr[136 * 4 + 0], 43)) {
                                        fprintf(stderr, "gpu_selftest shaderxform pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[136 * 4 + 0], gr[136 * 4 + 1], gr[136 * 4 + 2], crr[136 * 4 + 2],
                                                crr[136 * 4 + 1], crr[136 * 4 + 0]);
                                        result = -102;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(xs);
                fb_win_scene_close(xs);
            }
        }
        /* M3.4j: user-defined shader functions GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *ffdir = "tests/fixtures/we-shaderfunc";
            FbScene *ffs = nullptr;
            if (fb_win_scene_open((const uint8_t *)ffdir, strlen(ffdir), &ffs, nullptr, 0) != 0 || !ffs) {
                result = -103;
            } else {
                if (fb_win_scene_gpu_prepare(ffs, dev, ctx, nullptr, 0) != 0) {
                    result = -103;
                } else {
                    fb_win_scene_set_time(ffs, 0.0);
                    if (fb_win_scene_gpu_draw(ffs, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -104;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mF = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mF);
                        if (FAILED(hr) || !mF.pData) {
                            result = -104;
                        } else {
                            if (fb_win_scene_compose(ffs, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -105;
                            } else {
                                size_t badF = 0;
                                int mdF = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mF.pData), mF.RowPitch,
                                                    cpu.data(), W, H, &badF, &mdF)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderfunc: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badF, W * H, mdF);
                                    result = -105;
                                } else {
                                    /* layer world (32,18) 8x8 -> pixel (128,72); sample (136,80): (66,66,33). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mF.pData) + (size_t)80 * mF.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)80 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[136 * 4 + 0], 66) || !close_to(gr[136 * 4 + 1], 66) ||
                                        !close_to(gr[136 * 4 + 2], 33) || !close_to(crr[136 * 4 + 2], 66) ||
                                        !close_to(crr[136 * 4 + 1], 66) || !close_to(crr[136 * 4 + 0], 33)) {
                                        fprintf(stderr, "gpu_selftest shaderfunc pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[136 * 4 + 0], gr[136 * 4 + 1], gr[136 * 4 + 2], crr[136 * 4 + 2],
                                                crr[136 * 4 + 1], crr[136 * 4 + 0]);
                                        result = -106;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(ffs);
                fb_win_scene_close(ffs);
            }
        }
        /* M3.4k: #define macros + file-scope const GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *gldir = "tests/fixtures/we-shaderglobal";
            FbScene *gls = nullptr;
            if (fb_win_scene_open((const uint8_t *)gldir, strlen(gldir), &gls, nullptr, 0) != 0 || !gls) {
                result = -107;
            } else {
                if (fb_win_scene_gpu_prepare(gls, dev, ctx, nullptr, 0) != 0) {
                    result = -107;
                } else {
                    fb_win_scene_set_time(gls, 0.0);
                    if (fb_win_scene_gpu_draw(gls, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -108;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mG = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mG);
                        if (FAILED(hr) || !mG.pData) {
                            result = -108;
                        } else {
                            if (fb_win_scene_compose(gls, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -108;
                            } else {
                                size_t badG = 0;
                                int mdG = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mG.pData), mG.RowPitch,
                                                    cpu.data(), W, H, &badG, &mdG)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderglobal: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badG, W * H, mdG);
                                    result = -109;
                                } else {
                                    /* layer world (32,18) 8x8 -> pixel (128,72); sample (136,80): (81,81,41). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mG.pData) + (size_t)80 * mG.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)80 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[136 * 4 + 0], 81) || !close_to(gr[136 * 4 + 1], 81) ||
                                        !close_to(gr[136 * 4 + 2], 41) || !close_to(crr[136 * 4 + 2], 81) ||
                                        !close_to(crr[136 * 4 + 1], 81) || !close_to(crr[136 * 4 + 0], 41)) {
                                        fprintf(stderr, "gpu_selftest shaderglobal pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d)\n",
                                                gr[136 * 4 + 0], gr[136 * 4 + 1], gr[136 * 4 + 2], crr[136 * 4 + 2],
                                                crr[136 * 4 + 1], crr[136 * 4 + 0]);
                                        result = -110;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(gls);
                fb_win_scene_close(gls);
            }
        }
        /* M3.4l: vertex-stage custom shader GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *vtdir = "tests/fixtures/we-shadervert";
            FbScene *vts = nullptr;
            if (fb_win_scene_open((const uint8_t *)vtdir, strlen(vtdir), &vts, nullptr, 0) != 0 || !vts) {
                result = -111;
            } else {
                if (fb_win_scene_gpu_prepare(vts, dev, ctx, nullptr, 0) != 0) {
                    result = -111;
                } else {
                    fb_win_scene_set_time(vts, 0.0);
                    if (fb_win_scene_gpu_draw(vts, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -112;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mV = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mV);
                        if (FAILED(hr) || !mV.pData) {
                            result = -112;
                        } else {
                            if (fb_win_scene_compose(vts, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -112;
                            } else {
                                size_t badV = 0;
                                int mdV = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mV.pData), mV.RowPitch,
                                                    cpu.data(), W, H, &badV, &mdV)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shadervert: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badV, W * H, mdV);
                                    result = -113;
                                } else {
                                    /* transformed layer lands at px 176..207, py 76..107; sample (193,93).
                                     * (208,108) and (16,72) are background. */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mV.pData) + (size_t)93 * mV.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)93 * (size_t)W * 4;
                                    const uint8_t *gr0 =
                                        reinterpret_cast<const uint8_t *>(mV.pData) + (size_t)72 * mV.RowPitch;
                                    const uint8_t *gr1 =
                                        reinterpret_cast<const uint8_t *>(mV.pData) + (size_t)108 * mV.RowPitch;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[193 * 4 + 0], 51) || !close_to(gr[193 * 4 + 1], 51) ||
                                        !close_to(gr[193 * 4 + 2], 26) || !close_to(crr[193 * 4 + 2], 51) ||
                                        !close_to(crr[193 * 4 + 1], 51) || !close_to(crr[193 * 4 + 0], 26) ||
                                        !close_to(gr0[16 * 4 + 0], 25) || !close_to(gr0[16 * 4 + 2], 76) ||
                                        !close_to(gr1[208 * 4 + 0], 25) || !close_to(gr1[208 * 4 + 2], 76)) {
                                        fprintf(stderr,
                                                "gpu_selftest shadervert pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d) bg=(%d,%d,%d)\n",
                                                gr[193 * 4 + 0], gr[193 * 4 + 1], gr[193 * 4 + 2], crr[193 * 4 + 2],
                                                crr[193 * 4 + 1], crr[193 * 4 + 0], gr0[16 * 4 + 0], gr0[16 * 4 + 1],
                                                gr0[16 * 4 + 2]);
                                        result = -114;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(vts);
                fb_win_scene_close(vts);
            }
        }
        /* M3.4m: preprocessor conditionals + function-like macros GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *cndir = "tests/fixtures/we-shadercond";
            FbScene *cns = nullptr;
            if (fb_win_scene_open((const uint8_t *)cndir, strlen(cndir), &cns, nullptr, 0) != 0 || !cns) {
                result = -115;
            } else {
                if (fb_win_scene_gpu_prepare(cns, dev, ctx, nullptr, 0) != 0) {
                    result = -115;
                } else {
                    fb_win_scene_set_time(cns, 0.0);
                    if (fb_win_scene_gpu_draw(cns, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -115;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mN = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mN);
                        if (FAILED(hr) || !mN.pData) {
                            result = -115;
                        } else {
                            if (fb_win_scene_compose(cns, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -115;
                            } else {
                                size_t badN = 0;
                                int mdN = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mN.pData), mN.RowPitch,
                                                    cpu.data(), W, H, &badN, &mdN)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shadercond: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badN, W * H, mdN);
                                    result = -116;
                                } else {
                                    /* layer centered at world (32,18) -> px 112..143, py 56..87; sample (128,72). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mN.pData) + (size_t)72 * mN.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[128 * 4 + 0], 83) || !close_to(gr[128 * 4 + 1], 83) ||
                                        !close_to(gr[128 * 4 + 2], 41) || !close_to(crr[128 * 4 + 2], 83) ||
                                        !close_to(crr[128 * 4 + 1], 83) || !close_to(crr[128 * 4 + 0], 41) ||
                                        !close_to(gr[16 * 4 + 0], 25) || !close_to(gr[16 * 4 + 2], 76)) {
                                        fprintf(stderr,
                                                "gpu_selftest shadercond pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d) bg=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0], gr[16 * 4 + 0], gr[16 * 4 + 1],
                                                gr[16 * 4 + 2]);
                                        result = -117;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(cns);
                fb_win_scene_close(cns);
            }
        }
        /* M3.4n: structs GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *stdir = "tests/fixtures/we-shaderstruct";
            FbScene *sts = nullptr;
            if (fb_win_scene_open((const uint8_t *)stdir, strlen(stdir), &sts, nullptr, 0) != 0 || !sts) {
                result = -118;
            } else {
                if (fb_win_scene_gpu_prepare(sts, dev, ctx, nullptr, 0) != 0) {
                    result = -118;
                } else {
                    fb_win_scene_set_time(sts, 0.0);
                    if (fb_win_scene_gpu_draw(sts, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -119;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mS = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mS);
                        if (FAILED(hr) || !mS.pData) {
                            result = -119;
                        } else {
                            if (fb_win_scene_compose(sts, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -120;
                            } else {
                                size_t badS = 0;
                                int mdS = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mS.pData), mS.RowPitch,
                                                    cpu.data(), W, H, &badS, &mdS)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-shaderstruct: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badS, W * H, mdS);
                                    result = -120;
                                } else {
                                    /* layer centered at world (32,18) -> px 112..143, py 56..87; sample (128,72). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mS.pData) + (size_t)72 * mS.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[128 * 4 + 0], 56) || !close_to(gr[128 * 4 + 1], 56) ||
                                        !close_to(gr[128 * 4 + 2], 28) || !close_to(crr[128 * 4 + 2], 56) ||
                                        !close_to(crr[128 * 4 + 1], 56) || !close_to(crr[128 * 4 + 0], 28) ||
                                        !close_to(gr[16 * 4 + 0], 25) || !close_to(gr[16 * 4 + 2], 76)) {
                                        fprintf(stderr,
                                                "gpu_selftest shaderstruct pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d) bg=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0], gr[16 * 4 + 0], gr[16 * 4 + 1],
                                                gr[16 * 4 + 2]);
                                        result = -121;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(sts);
                fb_win_scene_close(sts);
            }
        }
        /* M3.3k: SceneScript project modules + scene-global scripts GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *smdir = "tests/fixtures/we-scriptmod";
            FbScene *sms = nullptr;
            if (fb_win_scene_open((const uint8_t *)smdir, strlen(smdir), &sms, nullptr, 0) != 0 || !sms) {
                result = -122;
            } else {
                if (fb_win_scene_gpu_prepare(sms, dev, ctx, nullptr, 0) != 0) {
                    result = -122;
                } else {
                    fb_win_scene_set_time(sms, 0.0);
                    if (fb_win_scene_gpu_draw(sms, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -123;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mM = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mM);
                        if (FAILED(hr) || !mM.pData) {
                            result = -123;
                        } else {
                            if (fb_win_scene_compose(sms, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -123;
                            } else {
                                size_t badM = 0;
                                int mdM = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mM.pData), mM.RowPitch,
                                                    cpu.data(), W, H, &badM, &mdM)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-scriptmod: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badM, W * H, mdM);
                                    result = -124;
                                } else {
                                    /* layer centered at world (32,18) -> px 112..143, py 56..87; sample (128,72). */
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mM.pData) + (size_t)72 * mM.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    auto close_to = [](int v, int e) { return v >= e - 8 && v <= e + 8; };
                                    if (!close_to(gr[128 * 4 + 0], 77) || !close_to(gr[128 * 4 + 1], 77) ||
                                        !close_to(gr[128 * 4 + 2], 26) || !close_to(crr[128 * 4 + 2], 77) ||
                                        !close_to(crr[128 * 4 + 1], 77) || !close_to(crr[128 * 4 + 0], 26) ||
                                        !close_to(gr[16 * 4 + 0], 25) || !close_to(gr[16 * 4 + 2], 76)) {
                                        fprintf(stderr,
                                                "gpu_selftest scriptmod pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d) bg=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2], crr[128 * 4 + 2],
                                                crr[128 * 4 + 1], crr[128 * 4 + 0], gr[16 * 4 + 0], gr[16 * 4 + 1],
                                                gr[16 * 4 + 2]);
                                        result = -125;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(sms);
                fb_win_scene_close(sms);
            }
        }
        /* M3.5a: 3D model layer GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *m3dir = "tests/fixtures/we-model3d";
            FbScene *m3s = nullptr;
            if (fb_win_scene_open((const uint8_t *)m3dir, strlen(m3dir), &m3s, nullptr, 0) != 0 || !m3s) {
                result = -126;
            } else {
                if (fb_win_scene_gpu_prepare(m3s, dev, ctx, nullptr, 0) != 0) {
                    result = -126;
                } else {
                    fb_win_scene_set_time(m3s, 0.0);
                    if (fb_win_scene_gpu_draw(m3s, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -127;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mQ = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mQ);
                        if (FAILED(hr) || !mQ.pData) {
                            result = -127;
                        } else {
                            if (fb_win_scene_compose(m3s, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -127;
                            } else {
                                size_t badQ = 0;
                                int mdQ = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mQ.pData), mQ.RowPitch,
                                                    cpu.data(), W, H, &badQ, &mdQ)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-model3d: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badQ, W * H, mdQ);
                                    result = -128;
                                } else {
                                    const uint8_t *gr =
                                        reinterpret_cast<const uint8_t *>(mQ.pData) + (size_t)72 * mQ.RowPitch;
                                    const uint8_t *crr = cpu.data() + (size_t)72 * (size_t)W * 4;
                                    const uint8_t *grb =
                                        reinterpret_cast<const uint8_t *>(mQ.pData) + (size_t)56 * mQ.RowPitch;
                                    const uint8_t *grd =
                                        reinterpret_cast<const uint8_t *>(mQ.pData) + (size_t)88 * mQ.RowPitch;
                                    const uint8_t *grbg =
                                        reinterpret_cast<const uint8_t *>(mQ.pData) + (size_t)16 * mQ.RowPitch;
                                    auto close_to = [](int v, int e, int tol) { return v >= e - tol && v <= e + tol; };
                                    /* centre pixel: GPU staging matches CPU (tol 8); bright top face at (144,56)
                                     * is clearly brighter than the dark lower face at (112,88); corner is background. */
                                    if (!close_to(gr[128 * 4 + 0], crr[128 * 4 + 0], 8) ||
                                        !close_to(gr[128 * 4 + 1], crr[128 * 4 + 1], 8) ||
                                        !close_to(gr[128 * 4 + 2], crr[128 * 4 + 2], 8) ||
                                        !(grb[144 * 4 + 0] > grd[112 * 4 + 0] + 20) ||
                                        !close_to(grbg[16 * 4 + 0], 26, 5) || !close_to(grbg[16 * 4 + 2], 77, 5)) {
                                        fprintf(stderr,
                                                "gpu_selftest model3d pixel: gpu=(%d,%d,%d) cpu=(%d,%d,%d) "
                                                "bright=%d dark=%d bg=(%d,%d,%d)\n",
                                                gr[128 * 4 + 0], gr[128 * 4 + 1], gr[128 * 4 + 2],
                                                crr[128 * 4 + 2], crr[128 * 4 + 1], crr[128 * 4 + 0],
                                                grb[144 * 4 + 0], grd[112 * 4 + 0], grbg[16 * 4 + 0], grbg[16 * 4 + 1],
                                                grbg[16 * 4 + 2]);
                                        result = -129;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(m3s);
                fb_win_scene_close(m3s);
            }
        }
        /* M3.5b: multi-part 3D model with per-vertex vn normals + material GPU vs CPU at 256x144. */
        if (result == 0) {
            const char *m32dir = "tests/fixtures/we-model3d2";
            FbScene *m32s = nullptr;
            if (fb_win_scene_open((const uint8_t *)m32dir, strlen(m32dir), &m32s, nullptr, 0) != 0 || !m32s) {
                result = -130;
            } else {
                if (fb_win_scene_gpu_prepare(m32s, dev, ctx, nullptr, 0) != 0) {
                    result = -130;
                } else {
                    fb_win_scene_set_time(m32s, 0.0);
                    if (fb_win_scene_gpu_draw(m32s, ctx, rtv, W, H, 0.0, 0.0) != 0) {
                        result = -131;
                    } else {
                        ctx->CopyResource(staging, target);
                        D3D11_MAPPED_SUBRESOURCE mR = {};
                        hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mR);
                        if (FAILED(hr) || !mR.pData) {
                            result = -131;
                        } else {
                            if (fb_win_scene_compose(m32s, 0.0, 0.0, cpu.data(), W, H) != 0) {
                                result = -131;
                            } else {
                                size_t badR = 0;
                                int mdR = 0;
                                if (!fb_gpu_compare(reinterpret_cast<const uint8_t *>(mR.pData), mR.RowPitch,
                                                    cpu.data(), W, H, &badR, &mdR)) {
                                    fprintf(stderr,
                                            "fb_win_scene_gpu_selftest: we-model3d2: %zu/%d pixels exceed tolerance "
                                            "(max diff %d)\n",
                                            badR, W * H, mdR);
                                    result = -132;
                                } else {
                                    const uint8_t *gr = reinterpret_cast<const uint8_t *>(mR.pData);
                                    auto gp = [&](int x, int y, int ch) { return (int)gr[(size_t)y * mR.RowPitch + (size_t)x * 4 + ch]; };
                                    auto cp = [&](int x, int y, int ch) { return (int)cpu[((size_t)y * W + (size_t)x) * 4 + ch]; };
                                    auto near_gpu_cpu = [&](int x, int y, int tol) {
                                        for (int ch = 0; ch < 3; ch++)
                                            if (std::abs(gp(x, y, ch) - cp(x, y, 2 - ch)) > tol) return false;
                                        return true;
                                    };
                                    /* GPU staging pixels match CPU at the same coordinates (red channel = R):
                                     * octa bright top (128,62) vs dark bottom (130,86); cube bright (215,51)
                                     * vs dark (224,61); background corner (16,16). */
                                    if (!near_gpu_cpu(130, 74, 8) || !near_gpu_cpu(128, 62, 8) ||
                                        !near_gpu_cpu(130, 86, 8) || !near_gpu_cpu(215, 51, 10) ||
                                        !near_gpu_cpu(224, 61, 10) ||
                                        !(gp(128, 62, 0) > gp(130, 86, 0) + 15) ||
                                        !(gp(215, 51, 0) > gp(224, 61, 0) + 30) ||
                                        !(std::abs(gp(16, 16, 0) - 26) <= 5 && std::abs(gp(16, 16, 2) - 77) <= 5)) {
                                        fprintf(stderr,
                                                "gpu_selftest model3d2 pixel: octa top=(%d) bottom=(%d) cube bright=(%d) "
                                                "dark=(%d) bg=(%d,%d,%d)\n",
                                                gp(128, 62, 0), gp(130, 86, 0), gp(215, 51, 0), gp(224, 61, 0),
                                                gp(16, 16, 0), gp(16, 16, 1), gp(16, 16, 2));
                                        result = -133;
                                    }
                                }
                            }
                            ctx->Unmap(staging, 0);
                        }
                    }
                }
                fb_win_scene_gpu_release(m32s);
                fb_win_scene_close(m32s);
            }
        }
    } while (0);

    if (staging) staging->Release();
    if (rtv) rtv->Release();
    if (target) target->Release();
    fb_win_scene_gpu_release(scene);
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    fb_win_scene_close(scene);
    return result;
}
