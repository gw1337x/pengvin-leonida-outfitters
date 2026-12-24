// Wardrobe Studio: the studio spots and the way back (JSON in host.data_dir()). All rights reserved.
#include "store.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace store {
namespace {

const Spot kBuiltIn[] = {
    {true, 600.5334f, 3762.0569f, 3.9900f, 0.613749f, "Default", true},
};

bool isBuiltInCopy(const Spot& s) {
    for (const Spot& b : kBuiltIn) {
        if (!b.set) continue;
        const float dx = s.x - b.x, dy = s.y - b.y, dz = s.z - b.z;
        if (s.name == b.name || dx * dx + dy * dy + dz * dz < 1.f) return true;
    }
    return false;
}

std::vector<Spot> g_spots;
int g_selected = -1;
Spot g_return;
DWORD g_returnPid = 0;

std::string locPath() {
    std::string d = lo_data_dir();
    if (!d.empty() && d.back() != '/') d.push_back('/');
    return d + "wardrobe_locations.json";
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

// Quote/escape-aware helpers for the flat object/array structure of wardrobe_locations.json.
size_t findKeyColon(const std::string& src, const char* key, size_t start = 0) {
    const std::string want(key);
    bool in_str = false;
    int depth = 0;
    for (size_t i = start; i < src.size(); ++i) {
        char c = src[i];
        if (in_str) {
            if (c == '\\' && i + 1 < src.size()) { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '{' || c == '[') { ++depth; continue; }
        if (c == '}' || c == ']') { --depth; continue; }
        if (c == '"') {
            std::string tok;
            size_t j = i + 1;
            for (; j < src.size(); ++j) {
                if (src[j] == '\\' && j + 1 < src.size()) { tok.push_back(src[++j]); continue; }
                if (src[j] == '"') break;
                tok.push_back(src[j]);
            }
            if (j >= src.size()) return std::string::npos;
            size_t k = j + 1;
            while (k < src.size() && (src[k] == ' ' || src[k] == '\t' || src[k] == '\r' || src[k] == '\n')) ++k;
            if (depth <= 1 && k < src.size() && src[k] == ':' && tok == want) return k;
            i = j;
        }
    }
    return std::string::npos;
}

size_t findMatching(const std::string& src, size_t openPos, char openCh, char closeCh) {
    int depth = 0;
    bool in_str = false;
    for (size_t i = openPos; i < src.size(); ++i) {
        char c = src[i];
        if (in_str) {
            if (c == '\\' && i + 1 < src.size()) { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') { in_str = true; continue; }
        if (c == openCh) ++depth;
        else if (c == closeCh && --depth == 0) return i;
    }
    return std::string::npos;
}

bool extractFloat(const std::string& obj, const char* key, float& out) {
    const size_t colon = findKeyColon(obj, key);
    if (colon == std::string::npos) return false;
    char* end = nullptr;
    const float v = std::strtof(obj.c_str() + colon + 1, &end);
    if (end == obj.c_str() + colon + 1 || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool extractU32(const std::string& obj, const char* key, DWORD& out) {
    const size_t colon = findKeyColon(obj, key);
    if (colon == std::string::npos) return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(obj.c_str() + colon + 1, &end, 10);
    if (end == obj.c_str() + colon + 1) return false;
    out = static_cast<DWORD>(v);
    return true;
}

bool extractString(const std::string& obj, const char* key, std::string& out) {
    const size_t colon = findKeyColon(obj, key);
    if (colon == std::string::npos) return false;
    size_t i = colon + 1;
    while (i < obj.size() && (obj[i] == ' ' || obj[i] == '\t' || obj[i] == '\r' || obj[i] == '\n')) ++i;
    if (i >= obj.size() || obj[i] != '"') return false;
    std::string val;
    for (++i; i < obj.size(); ++i) {
        if (obj[i] == '\\' && i + 1 < obj.size()) {
            char e = obj[++i];
            if (e == 'n') val.push_back('\n');
            else if (e == 'r') val.push_back('\r');
            else if (e == 't') val.push_back('\t');
            else val.push_back(e);
            continue;
        }
        if (obj[i] == '"') { out = val; return true; }
        val.push_back(obj[i]);
    }
    return false;
}

bool extractSubObject(const std::string& src, const char* key, std::string& out) {
    const size_t colon = findKeyColon(src, key);
    if (colon == std::string::npos) return false;
    size_t i = colon + 1;
    while (i < src.size() && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) ++i;
    if (i >= src.size() || src[i] != '{') return false;
    const size_t end = findMatching(src, i, '{', '}');
    if (end == std::string::npos) return false;
    out = src.substr(i, end - i + 1);
    return true;
}

Spot parseSpot(const std::string& obj) {
    Spot s;
    if (!extractFloat(obj, "x", s.x) || !extractFloat(obj, "y", s.y) || !extractFloat(obj, "z", s.z)) return s;
    extractFloat(obj, "heading", s.heading);
    extractString(obj, "name", s.name);
    s.set = true;
    return s;
}

void saveLocations() {
    std::ostringstream os;
    os << std::setprecision(9);
    os << "{\n  \"studios\": [";
    bool first = true;
    for (const Spot& s : g_spots) {
        if (s.builtIn) continue;
        os << (first ? "\n" : ",\n");
        first = false;
        os << "    {\"name\": \"" << jsonEscape(s.name) << "\", \"x\": " << s.x
           << ", \"y\": " << s.y << ", \"z\": " << s.z << ", \"heading\": " << s.heading << "}";
    }
    os << (first ? "]" : "\n  ]");
    if (g_selected >= 0 && g_selected < int(g_spots.size())) {
        os << ",\n  \"selected\": \"" << jsonEscape(g_spots[size_t(g_selected)].name) << "\"";
    }
    if (g_return.set) {
        os << ",\n  \"return_point\": {\"x\": " << g_return.x << ", \"y\": " << g_return.y
           << ", \"z\": " << g_return.z << ", \"heading\": " << g_return.heading << "}";
        os << ",\n  \"return_pid\": " << g_returnPid;
    }
    os << "\n}\n";
    const std::string dst = locPath();
    const std::string tmp = dst + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) { ws::log("store: can't write %s", dst.c_str()); return; }
        out << os.str();
    }
    lo_move_file_utf8(tmp.c_str(), dst.c_str());
}

void loadLocations() {
    g_spots.clear();
    for (const Spot& s : kBuiltIn)
        if (s.set) g_spots.push_back(s);
    std::ifstream in(locPath(), std::ios::binary);
    if (!in) {
        g_selected = g_spots.empty() ? -1 : 0;
        return;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string raw = ss.str();

    // Parse "studios": [ { ... }, ... ]
    const size_t scolon = findKeyColon(raw, "studios");
    if (scolon != std::string::npos) {
        size_t lb = scolon + 1;
        while (lb < raw.size() && (raw[lb] == ' ' || raw[lb] == '\t' || raw[lb] == '\r' || raw[lb] == '\n')) ++lb;
        if (lb < raw.size() && raw[lb] == '[') {
            const size_t rb = findMatching(raw, lb, '[', ']');
            if (rb != std::string::npos) {
                bool in_str = false;
                for (size_t i = lb + 1; i < rb; ++i) {
                    char c = raw[i];
                    if (in_str) {
                        if (c == '\\' && i + 1 < rb) { ++i; continue; }
                        if (c == '"') in_str = false;
                        continue;
                    }
                    if (c == '"') { in_str = true; continue; }
                    if (c == '{') {
                        const size_t o1 = findMatching(raw, i, '{', '}');
                        if (o1 == std::string::npos || o1 >= rb) break;
                        Spot s = parseSpot(raw.substr(i, o1 - i + 1));
                        if (s.set) {
                            if (s.name.empty()) s.name = ws::fmt("My studio %zu", g_spots.size() + 1);
                            if (!isBuiltInCopy(s)) g_spots.push_back(s);
                        }
                        i = o1;
                    }
                }
            }
        }
    }
    std::string oldObj;
    if (extractSubObject(raw, "studio", oldObj)) {
        Spot old = parseSpot(oldObj);
        if (old.set) {
            old.name = "My studio";
            if (!isBuiltInCopy(old)) g_spots.push_back(old);
        }
    }
    g_selected = g_spots.empty() ? -1 : 0;
    std::string want;
    if (extractString(raw, "selected", want)) {
        for (size_t i = 0; i < g_spots.size(); ++i)
            if (g_spots[i].name == want) g_selected = int(i);
    }
    std::string retObj;
    if (extractSubObject(raw, "return_point", retObj)) g_return = parseSpot(retObj);
    extractU32(raw, "return_pid", g_returnPid);
}

}  // namespace

void load() {
    loadLocations();
    ws::log("store: %zu studio spots (%s selected)", g_spots.size(),
            g_selected >= 0 ? g_spots[size_t(g_selected)].name.c_str() : "none");
}

Spot studio() { return g_selected >= 0 && g_selected < int(g_spots.size()) ? g_spots[size_t(g_selected)] : Spot{}; }
Spot returnPoint() { return g_return; }
void setReturnPoint(const Spot& s) {
    g_return = s;
    g_returnPid = s.set ? GetCurrentProcessId() : 0;
    saveLocations();
}
bool returnPointThisRun() { return g_return.set && g_returnPid == GetCurrentProcessId(); }
}
