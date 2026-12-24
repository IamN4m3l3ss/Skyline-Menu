// Saved values: settings/menu.ini.
#include "menu/internal.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace menu {

namespace {
std::filesystem::path g_valuesPath;
std::string g_savedText;
double g_nextSave = 0;

template <class F>
void ForEachSaved(F&& f) {
    for (Page& p : g_pages)
        for (Item& it : p.items)
            if (!it.noSave && (it.kind == Kind::Toggle || it.kind == Kind::Int || it.kind == Kind::Float ||
                               it.kind == Kind::List || (it.kind == Kind::Colour && it.colour)))
                f(KeyOf(p, it), it);
}

std::string ValuesText() {
    std::string out;
    ForEachSaved([&](const std::string& key, Item& it) {
        char v[48];
        switch (it.kind) {
        case Kind::Toggle: snprintf(v, sizeof v, "%d", it.flag->load() ? 1 : 0); break;
        case Kind::Float: snprintf(v, sizeof v, "%.4g", double(it.fvalue->load())); break;
        case Kind::Colour: snprintf(v, sizeof v, "%s", Hex(it.colour->get(), true).c_str()); break;
        default: snprintf(v, sizeof v, "%d", GetI(it)); break;
        }
        out += key + "=" + v + "\n";
    });
    return out;
}
}  // namespace

void SaveValues(double now) {
    if (g_valuesPath.empty() || now < g_nextSave)
        return;
    g_nextSave = now + 1.0;
    std::string text = ValuesText();
    if (text == g_savedText)
        return;
    const std::string tmp = g_valuesPath.string() + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f)
        return;
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), g_valuesPath.c_str()) == 0)
        g_savedText = text;
}

void FlushValues() {
    g_nextSave = 0;
    SaveValues(0);
}

void LoadValues(const std::filesystem::path& path) {
    g_valuesPath = path;
    g_savedText.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        g_savedText = ValuesText();  // nothing saved yet: write only once something changes
        return;
    }
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        text.append(buf, n);
    fclose(f);
    std::vector<std::pair<std::string, std::string>> kv;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        size_t eq = line.rfind('=');
        if (eq != std::string::npos)
            kv.emplace_back(line.substr(0, eq), line.substr(eq + 1));
    }
    ForEachSaved([&](const std::string& key, Item& it) {
        for (auto& [k, v] : kv) {
            if (k != key)
                continue;
            switch (it.kind) {
            case Kind::Toggle:
                it.flag->store(v == "1");
                it.anim = v == "1" ? 1.0f : 0.0f;
                break;
            case Kind::Float:
                it.fvalue->store(std::clamp(strtof(v.c_str(), nullptr), it.fmin, it.fmax));
                break;
            case Kind::Int:
                SetI(it, std::clamp(atoi(v.c_str()), it.imin, it.imax));
                break;
            case Kind::List:
                SetI(it, std::clamp(atoi(v.c_str()), 0, std::max(0, int(it.options.size()) - 1)));
                break;
            case Kind::Colour:
                if (v.size() == 9 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos) {
                    const uint32_t x = uint32_t(std::stoul(v.substr(1), nullptr, 16));
                    it.colour->v.store(IM_COL32((x >> 24) & 0xFF, (x >> 16) & 0xFF, (x >> 8) & 0xFF, x & 0xFF));
                } else if (!v.empty() && v[0] != '#' && !it.legacy.empty()) {  // was a list of named colours
                    it.colour->v.store(it.legacy[size_t(std::clamp(atoi(v.c_str()), 0, int(it.legacy.size()) - 1))]);
                }
                break;
            default:
                break;
            }
            break;
        }
    });
    g_savedText = ValuesText();
}

}  // namespace menu
