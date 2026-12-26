/*
 * frame-blood static Wallpaper Engine scene renderer (M3.0).
 * Clean-room implementation from the format notes in docs/m3-scenes-research.md.
 * See win_scene.h for the exported API and coordinate/format notes.
 */
#include "win_scene.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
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

struct Texture {
    int w = 0;
    int h = 0;
    bool nearest = false;
    std::vector<uint8_t> rgba;
};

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
    if (flags & 0x40) return fail("3D textures are unsupported");
    if (flags & 0x10) return fail("video textures are unsupported");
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
        if (ver == 4) {
            if (pos + 4 > n) return fail("truncated .tex container header");
            uint32_t is_video = fb_rd_u32(d + pos);
            pos += 4;
            if (is_video == 1) return fail("embedded MP4 texture is unsupported");
        }
        /* -1 (FIF_UNKNOWN) = raw GPU pixels; other ids are embedded FreeImage images. */
        if (free_fmt != -1) return fail("embedded FreeImage texture is unsupported");
    }
    if (pos + 4 > n) return fail("truncated mip table");
    uint32_t mip_count = fb_rd_u32(d + pos);
    pos += 4;
    if (mip_count == 0 || mip_count > 64) return fail("invalid mip count");
    /* Only mip 0 of image 0 is needed for static rendering. */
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
        return fail(b);
    }
    }
    std::vector<uint8_t> raw;
    const uint8_t *src = nullptr;
    if (is_lz4) {
        if (decomp == 0 || decomp > kMaxPixels * 4ull) return fail("invalid lz4 decompressed size");
        if ((uint64_t)decomp < expected) return fail("lz4 data smaller than mip");
        raw.resize(decomp);
        size_t got = fb_lz4_decompress(payload, byte_count, raw.data(), raw.size());
        if (got == (size_t)-1 || got != decomp) return fail("lz4 block decode failed");
        src = raw.data();
    } else {
        if ((uint64_t)byte_count < expected) return fail("mip payload too small");
        src = payload;
    }

    int ow = (int)std::min(img_w, w), oh = (int)std::min(img_h, h);
    out.w = ow;
    out.h = oh;
    out.nearest = (flags & 0x01) != 0;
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

enum class LayerKind { Solid, Image };

struct Layer {
    LayerKind kind = LayerKind::Solid;
    std::string label;
    bool has_id = false;
    long long id = 0;
    bool has_parent = false;
    long long parent_id = 0;
    double lx = 0, ly = 0; /* origin in scene units */
    double sx = 1, sy = 1;
    double angle = 0;      /* z rotation, radians */
    double w = 0, h = 0;   /* box size in scene units */
    double alpha = 1;
    double cr = 1, cg = 1, cb = 1;
    double parallax_x = 0, parallax_y = 0; /* parallaxDepth, scene-unit factor per cursor */
    bool skip = false;                     /* invalid transform detected at open */
    std::shared_ptr<Texture> tex;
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

/* Cached decoded scene state; composited on demand with a cursor parallax offset. */
struct FbScene {
    double ortho_w = 1920.0, ortho_h = 1080.0;
    double clear_r = 0.0, clear_g = 0.0, clear_b = 0.0;
    double cam_amount = kDefaultCameraParallaxAmount;
    double cam_delay = kDefaultCameraParallaxDelay;
    double cam_mouse = kDefaultCameraParallaxMouseInfluence;
    std::vector<Layer> layers;
    std::vector<float> canvas; /* reusable scratch buffer (npix * 4 floats) */
    double smooth_x = 0.0, smooth_y = 0.0;
    bool have_smooth = false;
    double last_ms = 0.0;
    FbGpu *gpu = nullptr; /* M3.1a D3D11 state, created lazily by fb_win_scene_gpu_prepare */
};

namespace {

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

static int32_t fb_open_scene(const std::string &dir, FbScene &sc, Diag &diag) {
    Vfs vfs;
    int err_code = 0;
    if (!fb_vfs_open(dir, vfs, diag, err_code)) return err_code;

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
    TexCache cache;
    cache.vfs = &vfs;
    int script_bound = 0;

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
            bool script = false;
            for (const char *k : {"visible", "alpha", "origin", "size", "scale", "angles", "color", "image"}) {
                if (fb_is_script_bound(obj.get(k))) script = true;
            }
            if (script) script_bound++;

            bool visible = true;
            if (obj.get("visible")) {
                bool vb = true;
                if (fb_json_bool(obj.get("visible"), vb)) visible = vb;
            }
            if (!visible) continue;

            double alpha = 1.0;
            if (obj.get("alpha")) {
                double a = 1.0;
                if (fb_json_num(obj.get("alpha"), a)) alpha = a;
            }
            alpha = std::clamp(alpha, 0.0, 1.0);
            if (alpha <= 0.0) continue;

            double color[3] = {1, 1, 1};
            fb_parse_color(obj.get("color"), color);
            double brightness = 1.0;
            if (obj.get("brightness")) {
                double b = 1.0;
                if (fb_json_num(obj.get("brightness"), b)) brightness = b;
            }
            for (int k = 0; k < 3; k++) color[k] = std::clamp(color[k] * brightness, 0.0, 1.0);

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
                for (int k = 0; k < 3; k++) color[k] = std::clamp(color[k] * brightness, 0.0, 1.0);
            }

            std::string image_path, material_path, particle, light, alignment;
            if (obj.get("image")) fb_json_str(obj.get("image"), image_path);
            if (obj.get("material")) fb_json_str(obj.get("material"), material_path);
            if (obj.get("particle")) fb_json_str(obj.get("particle"), particle);
            if (obj.get("light")) fb_json_str(obj.get("light"), light);
            if (obj.get("alignment")) fb_json_str(obj.get("alignment"), alignment);
            bool fullscreen = false;
            if (obj.get("fullscreen")) fb_json_bool(obj.get("fullscreen"), fullscreen);
            bool copybg = false;
            if (obj.get("copybackground")) fb_json_bool(obj.get("copybackground"), copybg);
            bool has_text = obj.get("text") != nullptr;
            const Json *soundv = obj.get("sound");
            bool has_sound = soundv && soundv->type == Json::Arr && !soundv->a.empty();
            const Json *fx = obj.get("effects");
            size_t fx_n = (fx && fx->type == Json::Arr) ? fx->a.size() : 0;

            Layer L;
            L.label = label;
            L.lx = origin[0];
            L.ly = origin[1];
            L.sx = scale[0];
            L.sy = scale[1];
            L.angle = angles[2]; /* WE angles are in radians */
            L.alpha = alpha;
            L.cr = color[0];
            L.cg = color[1];
            L.cb = color[2];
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
                    if (mmaterial.empty()) {
                        diag.add("%s: model '%s' has no material; layer skipped", label.c_str(), mpath.c_str());
                        continue;
                    }
                    mat_path = mmaterial;
                    if (mj.get("puppet")) {
                        std::string pup;
                        if (fb_json_str(mj.get("puppet"), pup) && !pup.empty())
                            diag.add("%s: puppet model '%s' approximated as a static quad", label.c_str(), mpath.c_str());
                    }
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
                    diag.add("%s: shader '%s' approximated as a plain image", label.c_str(), shader.c_str());
                std::string blending;
                if (pass0.get("blending")) fb_json_str(pass0.get("blending"), blending);
                if (!blending.empty() && blending != "normal" && blending != "translucent" && blending != "opaque" &&
                    blending != "premultiplied" && blending != "premultipliedalpha" && blending != "alpha")
                    diag.add("%s: blending '%s' rendered as normal alpha blend", label.c_str(), blending.c_str());
                std::string terr;
                std::shared_ptr<Texture> tex = fb_load_texture(cache, tex_raw, mat_path, terr);
                if (!tex) {
                    diag.add("%s: %s; layer skipped", label.c_str(), terr.c_str());
                    continue;
                }
                L.kind = LayerKind::Image;
                L.tex = tex;
                if (has_size && size[0] > 0 && size[1] > 0) {
                    L.w = size[0];
                    L.h = size[1];
                } else {
                    L.w = (double)tex->w;
                    L.h = (double)tex->h;
                }
                added = true;
            } else if (copybg) {
                diag.add("%s: copybackground layer skipped (unsupported)", label.c_str());
            } else if (!particle.empty()) {
                diag.add("%s: particle layer skipped (unsupported in M3.0)", label.c_str());
            } else if (has_text) {
                diag.add("%s: text layer skipped (unsupported)", label.c_str());
            } else if (!light.empty()) {
                diag.add("%s: light layer skipped (unsupported)", label.c_str());
            } else if (has_sound) {
                diag.add("%s: sound layer skipped (unsupported)", label.c_str());
            } else {
                diag.add("%s: unsupported object skipped (no image/solid payload)", label.c_str());
            }
            if (!added) continue;

            if (!alignment.empty() && alignment != "center" && alignment != "centre")
                diag.add("%s: alignment '%s' ignored (box centered)", label.c_str(), alignment.c_str());
            if (const Json *cbm = obj.get("colorBlendMode")) {
                double m = 0;
                if (fb_json_num(cbm, m) && std::fabs(m) > 1e-9)
                    diag.add("%s: colorBlendMode %g rendered as normal blending", label.c_str(), m);
            }
            if (fx_n > 0) diag.add("%s: %zu effect(s) skipped (not supported in M3.0)", label.c_str(), fx_n);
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
            layers.push_back(std::move(L));
        }
    }
    if (script_bound > 0) diag.add("%d script-bound value(s) rendered at their default values", script_bound);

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
    for (int i = 0; i < (int)layers.size(); i++) {
        if (layers[i].state != 0) continue;
        std::vector<int> chain;
        int parent_root = -1;
        int cur = i;
        while (cur >= 0 && layers[cur].state == 0) {
            if (chain.size() > 512) {
                diag.add("%s: parent chain too deep; local transform used", layers[cur].label.c_str());
                parent_root = -1;
                break;
            }
            layers[cur].state = 1;
            chain.push_back(cur);
            if (!layers[cur].has_parent) {
                parent_root = -1;
                break;
            }
            auto it = ids.find(layers[cur].parent_id);
            if (it == ids.end()) {
                diag.add("%s: parent id %lld not found; local transform used", layers[cur].label.c_str(),
                         layers[cur].parent_id);
                parent_root = -1;
                break;
            }
            int p = it->second;
            if (layers[p].state == 1) {
                diag.add("%s: parent cycle detected; local transform used", layers[cur].label.c_str());
                parent_root = -1;
                break;
            }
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
    return 0;
}

static double fb_mono_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

static void fb_parallax_offset(const FbScene &sc, const Layer &L, double cx, double cy,
                               double &ox, double &oy) {
    const double cam_scale = std::clamp(sc.cam_amount * sc.cam_mouse, 0.0, kMaxCameraParallaxScale);
    const double amp = kParallaxAmplitudeUnits * cam_scale;
    ox = std::clamp(L.parallax_x * amp * cx, -kMaxParallaxOffsetUnits, kMaxParallaxOffsetUnits);
    oy = -std::clamp(L.parallax_y * amp * cy, -kMaxParallaxOffsetUnits, kMaxParallaxOffsetUnits);
}

/* Composites cached layers over the clear color, premultiplied source-over. */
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

    for (const Layer &L : sc.layers) {
        if (L.skip) continue;
        if (L.w <= 0 || L.h <= 0) continue;
        /* Cursor parallax: shift the composed world translation for layers with a non-zero
         * parallaxDepth; layers without it (0, 0) never move. */
        double off_x = 0.0, off_y = 0.0;
        fb_parallax_offset(sc, L, cx, cy, off_x, off_y);
        Mat2 W = L.world;
        W.tx += off_x;
        W.ty += off_y;
        if (!fb_mat_finite(W)) continue;
        const double det = W.a * W.d - W.b * W.c;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) continue;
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
        if (!(fx1 > 0) || !(fy1 > 0) || !(fx0 < ow) || !(fy0 < oh)) continue;
        int x0 = (int)std::max(0.0, fx0);
        int x1 = (int)std::min((double)ow, fx1);
        int y0 = (int)std::max(0.0, fy0);
        int y1 = (int)std::min((double)oh, fy1);
        if (x0 >= x1 || y0 >= y1) continue;

        const double inv_det = 1.0 / det;
        const double ia = W.d * inv_det, ib = -W.b * inv_det;
        const double ic = -W.c * inv_det, id = W.a * inv_det;
        const double itx = -(ia * W.tx + ib * W.ty);
        const double ity = -(ic * W.tx + id * W.ty);
        const bool solid = (L.kind == LayerKind::Solid);
        const Texture *tex = solid ? nullptr : L.tex.get();
        if (!solid && (!tex || tex->w <= 0 || tex->h <= 0)) continue;
        const int tw = solid ? 0 : tex->w, th = solid ? 0 : tex->h;
        const uint8_t *trgba = solid ? nullptr : tex->rgba.data();
        const bool nearest = solid ? true : tex->nearest;
        const double cr = L.cr, cg = L.cg, cb = L.cb, la = L.alpha;

        for (int y = y0; y < y1; y++) {
            const double sy_s = scene_top - (y + 0.5) / cover;
            float *row = canvas.data() + ((size_t)y * (size_t)ow) * 4;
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
                } else {
                    double pr, pg, pb, pa;
                    if (nearest) {
                        int tx = (int)std::floor(u * tw);
                        int ty = (int)std::floor(v * th);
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
                        const double fx = u * tw - 0.5, fy = v * th - 0.5;
                        const double flx = std::floor(fx), fly = std::floor(fy);
                        const double wx = fx - flx, wy = fy - fly;
                        int ix0 = (int)flx, iy0 = (int)fly;
                        int ix1 = ix0 + 1, iy1 = iy0 + 1;
                        if (ix0 < 0) ix0 = 0;
                        if (ix0 > tw - 1) ix0 = tw - 1;
                        if (ix1 < 0) ix1 = 0;
                        if (ix1 > tw - 1) ix1 = tw - 1;
                        if (iy0 < 0) iy0 = 0;
                        if (iy0 > th - 1) iy0 = th - 1;
                        if (iy1 < 0) iy1 = 0;
                        if (iy1 > th - 1) iy1 = th - 1;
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

} // namespace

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
    fb_win_scene_gpu_release(scene);
    delete scene;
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
    ID3D11InputLayout *layout = nullptr;
    ID3D11BlendState *blend = nullptr;
    ID3D11RasterizerState *raster = nullptr;
    ID3D11SamplerState *sampler_linear = nullptr;
    ID3D11SamplerState *sampler_point = nullptr;
    ID3D11ShaderResourceView *white_srv = nullptr;
    ID3D11Buffer *vb = nullptr;
    UINT vb_verts = 0;
    std::map<const Texture *, ID3D11ShaderResourceView *> srvs;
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
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float4 main(PSIn i) : SV_Target { return tex0.Sample(smp0, i.uv) * i.col; }\n";

static void fb_gpu_destroy(FbGpu *g) {
    if (!g) return;
    if (g->vb) g->vb->Release();
    for (auto &kv : g->srvs)
        if (kv.second) kv.second->Release();
    if (g->white_srv) g->white_srv->Release();
    if (g->sampler_point) g->sampler_point->Release();
    if (g->sampler_linear) g->sampler_linear->Release();
    if (g->raster) g->raster->Release();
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

static bool fb_gpu_compare(const uint8_t *gpu_rgba, UINT pitch, const uint8_t *cpu_bgra, int w, int h,
                           size_t *out_bad, int *out_max_diff) {
    const size_t total = (size_t)w * (size_t)h;
    size_t bad = 0;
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
            /* Per-channel rounding tolerance: <= 4.
             * ponytail: 1% mismatch budget + max 16 ceiling covers rasterizer edge pixels;
             * fixture currently matches within 1 LSB on every pixel. */
            if (d > 4) bad++;
        }
    }
    if (out_bad) *out_bad = bad;
    if (out_max_diff) *out_max_diff = max_diff;
    return bad * 100 <= total && max_diff <= 16;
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
        for (int pass = 0; pass < 2; pass++) {
            D3D11_SAMPLER_DESC sd = {};
            sd.Filter = pass == 0 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MinLOD = 0;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            ID3D11SamplerState **slot = pass == 0 ? &g->sampler_linear : &g->sampler_point;
            hr = dev->CreateSamplerState(&sd, slot);
            if (FAILED(hr) || !*slot) {
                d.add("CreateSamplerState failed (0x%08lx)", (unsigned long)hr);
                return fail(-3);
            }
        }

        const uint8_t white[4] = {255, 255, 255, 255};
        if (!fb_gpu_upload_texture(dev, white, 1, 1, &g->white_srv, "solid white", d)) return fail(-4);

        UINT active = 0;
        for (const Layer &L : scene->layers) {
            if (L.skip || L.w <= 0 || L.h <= 0) continue;
            active++;
            if (L.kind != LayerKind::Image) continue;
            const Texture *t = L.tex.get();
            if (!t || t->w <= 0 || t->h <= 0) continue;
            if (g->srvs.find(t) != g->srvs.end()) continue;
            ID3D11ShaderResourceView *srv = nullptr;
            if (!fb_gpu_upload_texture(dev, t->rgba.data(), t->w, t->h, &srv, L.label.c_str(), d)) return fail(-4);
            g->srvs[t] = srv;
        }
        const UINT cap = std::max<UINT>(1, active) * 6;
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
    };
    try {
        std::vector<DrawItem> items;
        items.reserve(scene->layers.size());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        HRESULT hr = ctx->Map(g->vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) return -3;
        FbGpuVertex *verts = reinterpret_cast<FbGpuVertex *>(mapped.pData);
        UINT cursor = 0;
        bool overflow = false;
        for (const Layer &L : scene->layers) {
            if (L.skip || L.w <= 0 || L.h <= 0) continue;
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
            if (L.kind == LayerKind::Image) {
                const Texture *t = L.tex.get();
                if (!t || t->w <= 0 || t->h <= 0) continue;
                auto it = g->srvs.find(t);
                if (it == g->srvs.end()) continue;
                srv = it->second;
                point = t->nearest;
            }
            const double hw = L.w * 0.5, hh = L.h * 0.5;
            const double cdx[4] = {-hw, hw, hw, -hw};
            const double cdy[4] = {-hh, -hh, hh, hh};
            const float uu[4] = {0.0f, 1.0f, 1.0f, 0.0f};
            const float vv[4] = {1.0f, 1.0f, 0.0f, 0.0f};
            const float cr = (float)(L.cr * L.alpha), cg = (float)(L.cg * L.alpha);
            const float cb = (float)(L.cb * L.alpha), ca = (float)L.alpha;
            FbGpuVertex corner[4];
            for (int k = 0; k < 4; k++) {
                const double sx = W.a * cdx[k] + W.b * cdy[k] + W.tx;
                const double sy = W.c * cdx[k] + W.d * cdy[k] + W.ty;
                const double px = (sx - scene_left) * cover;
                const double py = (scene_top - sy) * cover;
                corner[k].x = (float)((px / (double)out_w) * 2.0 - 1.0);
                corner[k].y = (float)(1.0 - (py / (double)out_h) * 2.0);
                corner[k].u = uu[k];
                corner[k].v = vv[k];
                corner[k].r = cr;
                corner[k].g = cg;
                corner[k].b = cb;
                corner[k].a = ca;
            }
            const int order[6] = {0, 1, 2, 0, 2, 3};
            for (int k = 0; k < 6; k++) verts[cursor + k] = corner[order[k]];
            items.push_back({cursor, srv, point});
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
        for (const DrawItem &it : items) {
            ID3D11SamplerState *smp = it.point ? g->sampler_point : g->sampler_linear;
            ctx->PSSetSamplers(0, 1, &smp);
            ctx->PSSetShaderResources(0, 1, &it.srv);
            ctx->Draw(6, it.start);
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
        const int32_t codes[2][3] = {{-6, -7, -8}, {-9, -10, -11}};
        for (int pass = 0; pass < 2 && result == 0; pass++) {
            const double cx = cursors[pass][0], cy = cursors[pass][1];
            if (fb_win_scene_gpu_draw(scene, ctx, rtv, W, H, cx, cy) != 0) { result = codes[pass][0]; break; }
            ctx->CopyResource(staging, target);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(hr) || !mapped.pData) { result = codes[pass][1]; break; }
            if (fb_win_scene_compose(scene, cx, cy, cpu.data(), W, H) != 0) {
                ctx->Unmap(staging, 0);
                result = -12;
                break;
            }
            size_t bad = 0;
            int max_diff = 0;
            bool ok = fb_gpu_compare(reinterpret_cast<const uint8_t *>(mapped.pData), mapped.RowPitch, cpu.data(), W, H,
                                     &bad, &max_diff);
            ctx->Unmap(staging, 0);
            if (!ok) {
                fprintf(stderr,
                        "fb_win_scene_gpu_selftest: cursor (%.2f,%.2f): %zu/%d pixels exceed tolerance (max diff %d)\n",
                        cx, cy, bad, W * H, max_diff);
                result = codes[pass][2];
                break;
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
