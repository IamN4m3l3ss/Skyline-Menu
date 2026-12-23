#include "radio/cover.h"

#include "host/pengvin.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

// stb_image 2.34 (third_party/stb, public domain / MIT, Sean Barrett)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 6000
#include <stb/stb_image.h>
#pragma GCC diagnostic pop

namespace radio {
namespace {

using Bytes = std::vector<uint8_t>;
constexpr size_t kMost = 24u << 20;  // bytes of one picture

bool Take(std::ifstream& f, Bytes& b, size_t n) {
    if (n > kMost)
        return false;
    b.resize(n);
    return bool(f.read(reinterpret_cast<char*>(b.data()), std::streamsize(n)));
}
uint32_t Be(const uint8_t* p, int n) {
    uint32_t v = 0;
    while (n--)
        v = v << 8 | *p++;
    return v;
}

Bytes FromFlac(std::ifstream& f) {
    Bytes best, b, h;
    for (int i = 0; i < 64 && Take(f, h, 4); ++i) {
        const size_t size = Be(h.data() + 1, 3);
        if ((h[0] & 0x7F) != 6) {
            f.seekg(std::streamoff(size), std::ios::cur);
        } else {  // picture: kind, type, description, width, height, depth, colours, data
            if (!Take(f, b, size) || size < 32)
                break;
            size_t at = 4;
            for (int k = 0; k < 2 && at + 4 <= size; ++k)
                at += 4 + size_t(Be(&b[at], 4));
            if (at + 20 <= size) {
                const size_t n = Be(&b[at + 16], 4);
                if (n <= size - at - 20 && (best.empty() || Be(b.data(), 4) == 3))  // 3 = front cover
                    best.assign(b.begin() + std::ptrdiff_t(at + 20), b.begin() + std::ptrdiff_t(at + 20 + n));
            }
        }
        if (h[0] & 0x80)
            break;
    }
    return best;
}

Bytes FromMp3(std::ifstream& f, const uint8_t* head) {  // the 10 bytes of an ID3v2 header
    auto safe = [](const uint8_t* p) { return size_t(p[0] & 127) << 21 | size_t(p[1] & 127) << 14 | size_t(p[2] & 127) << 7 | (p[3] & 127); };
    const int version = head[3];
    Bytes best, b;
    if (version < 2 || version > 4 || (head[5] & 0xC0) || !Take(f, b, safe(head + 6)))  // rewritten bytes / extra header: rare
        return best;
    const size_t idLen = version == 2 ? 3 : 4, headLen = version == 2 ? 6 : 10;
    for (size_t at = 0; at + headLen < b.size() && b[at];) {
        const uint8_t* p = &b[at];
        const size_t n = version == 2 ? Be(p + 3, 3) : version == 3 ? Be(p + 4, 4) : safe(p + 4);
        at += headLen;
        if (!n || n > b.size() - at)
            break;
        if (std::memcmp(p, version == 2 ? "PIC" : "APIC", idLen) == 0 && n > 8) {
            const uint8_t *q = &b[at], *end = q + n;
            const bool wide = q[0] == 1 || q[0] == 2;
            ++q;
            if (version == 2)
                q += 3;
            else
                while (q < end && *q++) {}
            const int type = q < end ? *q++ : 0;
            if (wide) {
                while (q + 1 < end && (q[0] || q[1]))
                    q += 2;
                q += 2;
            } else {
                while (q < end && *q++) {}
            }
            if (q < end && (best.empty() || type == 3))
                best.assign(q, end);
        }
        at += n;
    }
    return best;
}

Bytes Beside(const std::filesystem::path& song) {
    for (const char* name : {"cover", "folder", "front", "Cover", "Folder"})
        for (const char* ext : {".jpg", ".png", ".jpeg"}) {
            std::ifstream f(song.parent_path() / (std::string(name) + ext), std::ios::binary | std::ios::ate);
            Bytes b;
            if (f && f.tellg() > 0) {
                const size_t n = size_t(f.tellg());
                f.seekg(0);
                if (Take(f, b, n))
                    return b;
            }
        }
    return {};
}

// ---- tags: title and artist
void Utf8(std::string& out, uint32_t c) {
    if (c < 0x80)
        out += char(c);
    else if (c < 0x800)
        out += char(0xC0 | c >> 6), out += char(0x80 | (c & 63));
    else if (c < 0x10000)
        out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
    else
        out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 63)), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
}
// An ID3v2 text frame (encoding byte, then text) as UTF-8; values split by NUL (2.4) joined with ", ".
std::string Id3Text(const uint8_t* q, size_t n) {
    std::string out;
    if (!n)
        return out;
    const int enc = q[0];
    ++q, --n;
    auto sep = [&] {
        if (!out.empty() && out.back() != ' ')
            out += ", ";
    };
    if (enc == 1 || enc == 2) {  // UTF-16 with BOM / big endian
        bool be = enc == 2;
        for (size_t i = 0; i + 1 < n; i += 2) {
            uint32_t c = be ? uint32_t(q[i]) << 8 | q[i + 1] : uint32_t(q[i + 1]) << 8 | q[i];
            if (c == 0xFEFF || c == 0xFFFE) {
                if (c == 0xFFFE)
                    be = !be;
                continue;
            }
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                const uint32_t lo = be ? uint32_t(q[i + 2]) << 8 | q[i + 3] : uint32_t(q[i + 3]) << 8 | q[i + 2];
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00), i += 2;
            }
            if (!c)
                sep();
            else
                Utf8(out, c);
        }
    } else {
        for (size_t i = 0; i < n; ++i)
            if (!q[i])
                sep();
            else if (enc == 3)
                out += char(q[i]);
            else
                Utf8(out, q[i]);  // ISO-8859-1
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == ','))
        out.pop_back();
    return out;
}
void TagsMp3(std::ifstream& f, const uint8_t* head, Tags& t) {
    auto safe = [](const uint8_t* p) { return size_t(p[0] & 127) << 21 | size_t(p[1] & 127) << 14 | size_t(p[2] & 127) << 7 | (p[3] & 127); };
    const int version = head[3];
    Bytes b;
    if (version < 2 || version > 4 || (head[5] & 0xC0) || !Take(f, b, safe(head + 6)))
        return;
    const size_t idLen = version == 2 ? 3 : 4, headLen = version == 2 ? 6 : 10;
    for (size_t at = 0; at + headLen < b.size() && b[at];) {
        const uint8_t* p = &b[at];
        const size_t n = version == 2 ? Be(p + 3, 3) : version == 3 ? Be(p + 4, 4) : safe(p + 4);
        at += headLen;
        if (!n || n > b.size() - at)
            break;
        if (!std::memcmp(p, version == 2 ? "TT2" : "TIT2", idLen))
            t.title = Id3Text(&b[at], n);
        else if (!std::memcmp(p, version == 2 ? "TP1" : "TPE1", idLen))
            t.artist = Id3Text(&b[at], n);
        at += n;
    }
}
uint32_t Le(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void TagsFlac(std::ifstream& f, Tags& t) {
    Bytes h, b;
    for (int i = 0; i < 64 && Take(f, h, 4); ++i) {
        const size_t size = Be(h.data() + 1, 3);
        if ((h[0] & 0x7F) != 4) {  // 4 = Vorbis comments: vendor, count, "KEY=value" (little endian lengths)
            f.seekg(std::streamoff(size), std::ios::cur);
        } else {
            if (!Take(f, b, size) || size < 8)
                return;
            size_t at = 4 + size_t(Le(b.data()));
            if (at + 4 > size)
                return;
            uint32_t count = Le(&b[at]);
            at += 4;
            for (; count-- && at + 4 <= size;) {
                const size_t n = Le(&b[at]);
                at += 4;
                if (n > size - at)
                    return;
                std::string kv(reinterpret_cast<const char*>(&b[at]), n);
                at += n;
                const size_t eq = kv.find('=');
                if (eq == std::string::npos)
                    continue;
                std::string key = kv.substr(0, eq);
                for (char& c : key)
                    c = char(std::toupper(uint8_t(c)));
                const std::string value = kv.substr(eq + 1);
                if (key == "TITLE" && t.title.empty())
                    t.title = value;
                else if (key == "ARTIST")
                    t.artist += (t.artist.empty() ? "" : ", ") + value;
            }
            return;
        }
        if (h[0] & 0x80)
            return;
    }
}

// RGBA made smaller: each new pixel is the average of the area it covers, see-through parts counting less.
Bytes Shrink(const uint8_t* px, int w, int h, int tw, int th) {
    auto sum = [](const float* in, size_t step, int from, int to, float* out) {  // one row or column, 4 floats a pixel
        const double scale = double(from) / to;
        for (int x = 0; x < to; ++x) {
            const double a = x * scale, b = std::min((x + 1) * scale, double(from));
            float acc[4] = {};
            for (int i = int(a); i < from && i < b; ++i) {
                const float part = float((std::min(b, i + 1.0) - std::max(a, double(i))) / scale);
                for (int c = 0; c < 4; ++c)
                    acc[c] += in[size_t(i) * step + size_t(c)] * part;
            }
            for (int c = 0; c < 4; ++c)
                out[size_t(x) * 4 + size_t(c)] = acc[c];
        }
    };
    std::vector<float> half(size_t(tw) * size_t(h) * 4), line(size_t(std::max(w, h)) * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = px + (size_t(y) * size_t(w) + size_t(x)) * 4;
            for (int c = 0; c < 3; ++c)
                line[size_t(x) * 4 + size_t(c)] = float(p[c]) * float(p[3]) / 255.0f;
            line[size_t(x) * 4 + 3] = p[3];
        }
        sum(line.data(), 4, w, tw, &half[size_t(y) * size_t(tw) * 4]);
    }
    Bytes out(size_t(tw) * size_t(th) * 4);
    for (int x = 0; x < tw; ++x) {
        sum(&half[size_t(x) * 4], size_t(tw) * 4, h, th, line.data());
        for (int y = 0; y < th; ++y) {
            uint8_t* o = &out[(size_t(y) * size_t(tw) + size_t(x)) * 4];
            const float *in = &line[size_t(y) * 4], alpha = in[3];
            for (int c = 0; c < 3; ++c)
                o[c] = uint8_t(std::clamp(alpha > 0 ? in[c] * 255.0f / alpha : 0.0f, 0.0f, 255.0f) + 0.5f);
            o[3] = uint8_t(std::clamp(alpha, 0.0f, 255.0f) + 0.5f);
        }
    }
    return out;
}

}  // namespace

Tags LoadTags(const std::filesystem::path& song) {
    Tags t;
    {
        std::ifstream f(song, std::ios::binary);
        uint8_t h[10] = {};
        if (f.read(reinterpret_cast<char*>(h), 10)) {
            if (!std::memcmp(h, "fLaC", 4))
                f.seekg(4), TagsFlac(f, t);
            else if (!std::memcmp(h, "ID3", 3))
                TagsMp3(f, h, t);
        }
    }
    if (t.title.empty()) {  // the file name: "[NN. ]Artist - Title", or the whole name
        std::string name = song.stem().string();
        size_t i = 0;
        while (i < name.size() && std::isdigit(uint8_t(name[i])))
            ++i;
        if (i && i < name.size() && (name[i] == '.' || name[i] == ' ' || name[i] == '-')) {
            while (i < name.size() && (name[i] == '.' || name[i] == ' ' || name[i] == '-'))
                ++i;
            name = name.substr(i);
        }
        if (const size_t d = name.find(" - "); d != std::string::npos && t.artist.empty())
            t.artist = name.substr(0, d), t.title = name.substr(d + 3);
        else
            t.title = name;
    }
    return t;
}

std::vector<uint8_t> LoadCover(const std::filesystem::path& song) {
    Bytes file;
    {
        std::ifstream f(song, std::ios::binary);
        uint8_t h[10] = {};
        if (f.read(reinterpret_cast<char*>(h), 10)) {
            if (!std::memcmp(h, "fLaC", 4))
                f.seekg(4), file = FromFlac(f);
            else if (!std::memcmp(h, "ID3", 3))
                file = FromMp3(f, h);
        }
    }
    if (file.empty())
        file = Beside(song);
    int w = 0, h = 0, n = 0;
    uint8_t* px = file.empty() ? nullptr : stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &n, 4);
    if (!px)
        return {};
    // The middle square, each of our pixels the average of what it covers; corners rounded, half a pixel soft.
    const int side = std::min(w, h), x0 = (w - side) / 2, y0 = (h - side) / 2, S = kCoverSize;
    std::vector<uint8_t> out(size_t(S) * S * 4);
    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            const int ax = x0 + int(int64_t(x) * side / S), bx = std::max(ax + 1, x0 + int(int64_t(x + 1) * side / S));
            const int ay = y0 + int(int64_t(y) * side / S), by = std::max(ay + 1, y0 + int(int64_t(y + 1) * side / S));
            uint32_t sum[3] = {}, count = 0;
            for (int j = ay; j < by; ++j)
                for (int i = ax; i < bx; ++i, ++count)
                    for (int c = 0; c < 3; ++c)
                        sum[c] += px[(size_t(j) * size_t(w) + size_t(i)) * 4 + size_t(c)];
            uint8_t* o = &out[(size_t(y) * S + size_t(x)) * 4];
            for (int c = 0; c < 3; ++c)
                o[c] = uint8_t(sum[c] / count);
            constexpr float r = 30, half = kCoverSize / 2.0f;
            const float dx = std::max(std::fabs(float(x) + 0.5f - half) - (half - r), 0.0f), dy = std::max(std::fabs(float(y) + 0.5f - half) - (half - r), 0.0f);
            o[3] = uint8_t(std::clamp(r - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f) * 255);
        }
    stbi_image_free(px);
    return out;
}

bool DecodeImage(const std::filesystem::path& file, std::vector<uint8_t>& rgba, int& w, int& h) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size == 0 || size > 64u << 20)
        return false;
    std::vector<uint8_t> data(size);
    std::ifstream f(file, std::ios::binary);
    if (!f.read(reinterpret_cast<char*>(data.data()), std::streamsize(size)))
        return false;
    int n = 0;
    uint8_t* px = stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &n, 4);
    if (!px)
        return false;
    const bool ok = w > 0 && h > 0 && w <= 4096 && h <= 4096;
    if (ok && std::max(w, h) > pengvin::kMaxCanvas) {
        const double scale = double(pengvin::kMaxCanvas) / std::max(w, h);
        const int tw = std::max(1, int(w * scale)), th = std::max(1, int(h * scale));
        rgba = Shrink(px, w, h, tw, th);
        w = tw, h = th;
    } else if (ok) {
        rgba.assign(px, px + size_t(w) * size_t(h) * 4);
    }
    stbi_image_free(px);
    return ok;
}

}  // namespace radio
