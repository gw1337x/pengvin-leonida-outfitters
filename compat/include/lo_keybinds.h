#pragma once
// The player's own key bindings, as PengVIn keeps them: config.toml's [input] key_binds, which is "built-in", the
// path of a bindings file, or the bindings themselves ([input.key_binds.keys]). They are used only while
// [input] keyboard_mouse is on. Stands in for the bindings.ini / controls.ini search upstream does on Windows.

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

namespace lokeys {
inline std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// What config.toml says: the bindings' path, or their own text.
struct Choice {
    std::string path, text;
};
inline Choice choice(const std::string &config) {
    Choice c;
    std::string section;
    bool used = true;
    for (size_t at = 0; at < config.size();) {
        size_t end = config.find('\n', at);
        if (end == std::string::npos) end = config.size();
        const std::string line = trim(config.substr(at, end - at));
        at = end + 1;
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        if (section == "input.key_binds.keys") c.text += line + "\n";
        if (section != "input") continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (name == "keyboard_mouse") used = value.rfind("false", 0) != 0;
        if (name == "key_binds" && value.size() > 1 && value[0] == '"') c.path = value.substr(1, value.find('"', 1) - 1);
    }
    if (!used) return {};
    if (c.path == "built-in") c.path.clear();
    return c;
}

inline std::string file(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return f ? std::string(std::istreambuf_iterator<char>(f), {}) : std::string();
}

// The text of the bindings in use, or empty for PengVIn's built-in keys (A / D to turn).
inline std::string read() {
    const char *home = std::getenv("HOME"), *config = std::getenv("XDG_CONFIG_HOME");
    std::string dir = config && *config ? config : home ? std::string(home) + "/.config" : std::string();
    if (dir.empty()) return {};
    dir += "/PengVIn/";
    Choice c = choice(file(dir + "config.toml"));
    if (!c.text.empty() || c.path.empty()) return c.text;
    if (c.path.rfind("~/", 0) == 0 && home) c.path = home + c.path.substr(1);
    if (c.path[0] != '/') c.path = dir + c.path;
    return file(c.path);
}
}  // namespace lokeys
