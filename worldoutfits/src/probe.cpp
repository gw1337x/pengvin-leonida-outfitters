// World outfits (Wardrobe Studio, Immersive version): loads the list of places and runs the spots. All rights reserved.
// Adapted for PengVIn native Linux Mod ABI v1.8 (no DllMain; logs via host.log; state in host.data_dir).
#include <cstdarg>
#include <fstream>
#include <sstream>

#include "game.h"
#include "locker_scene.h"

namespace {
constexpr uint32_t kBuild = 1794606036u, kImageSize = 0x0B06D000u;
}

namespace util {
std::string fmt(const char* f, ...) {
    char b[1200];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    return b;
}
void log(const char* f, ...) {
    char b[1200];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    lo_log_line(2, b);
}
void notify(const char* f, ...) {
    char b[300];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    log("SAY: %s", b);
}
std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}
std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
double now() { return lo_monotonic_sec(); }
}

namespace {
spots::File g_file;

spots::Runner& runner() {
    static spots::Runner r(game::get());
    return r;
}

std::string readText() {
    const char* path = lo_places_path();
    if (!path || !*path) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}
spots::File readData() {
    spots::File f = spots::parse(readText());
    for (spots::Spot& s : f.spots) s.key = s.model.empty() ? 0 : util::modelKey(s.model), s.objectKey = s.object.empty() ? 0 : util::modelKey(s.object);
    for (const std::string& l : f.bad) util::log("file: left out, not understood: %s", l.c_str());
    for (const std::string& id : f.unplaced) util::log("file: %s has no place yet", id.c_str());
    game::setIgnoredStates(f.ignoreStates);
    game::setHoldControl(f.holdControl);
    game::setGameScene(f.gameScene);
    game::setOpenLocker(f.openLocker);
    game::setGlowCover(f.glowCover);
    game::setBlockMelee(f.blockMelee);
    game::setPopup(f.popup, f.popupWorn, f.popupSeconds);
    game::setPromptWords(f.hold > 0 ? f.holdWords : "", f.holdDefinition, f.promptFlags);
    util::log("file: %d spot(s), ignore_owned %d, hold_control %d%s%s", int(f.spots.size()), int(f.ignoreOwned), int(f.holdControl),
              f.ignoreStates.empty() ? "" : ", ignored states: ", f.ignoreStates.c_str());
    return f;
}

void setLook(const spots::File& f, bool* on, spots::Look* l) {
    const auto it = f.looks.find(f.glow);
    *on = it != f.looks.end();
    if (*on) *l = it->second;
    util::log("glow: %d of %d, %s, within %.0f m", f.glow, int(f.looks.size()), *on ? l->name.c_str() : "off", f.glowDistance);
}
void show(const spots::File& f) {
    spots::Settings st;
    g_file = f;
    st.glowWithin = f.glowDistance, st.tryCamera = f.tryCamera, st.tryFade = f.tryFade;
    st.fadeMs = int(f.fade * 1000), st.darkMs = int(f.dark * 1000), st.holdMs = int(f.hold * 1000), st.wearButton = f.holdDefinition == spots::kStoreSecond;
    setLook(f, &st.glows, &st.look);
    st.ignoreOwned = f.ignoreOwned;
    runner().forgetTaken();
    runner().set(f.spots, st);
}

bool menuOpen() { return lo_menu_open(); }

bool checkBuild() {
    const uint32_t ver = getGameVersion();
    const uint32_t img = lo_title_image_size();
    if (getGameBase() && ver == kBuild && img >= kImageSize) return true;
    util::log("NOT on: made for build %u (image %X), this is %u (image %X)", kBuild, kImageSize, ver, img);
    return false;
}

void scriptMain() {
    static bool started = false;
    if (started || !checkBuild()) for (;;) WAIT(1000);
    started = true;
    game::g_menuOpen = menuOpen;
    game::cleanAfterReload();
    for (spots::Player p; game::get().stopped() || !game::get().player(&p) || p.who < 0;) WAIT(500);
    const spots::File file = readData();
    if (file.spots.empty()) {
        util::log("NOT on: no places in WorldOutfits_places.txt");
        for (;;) WAIT(1000);
    }
    show(file);
    spots::Runner& r = runner();
    for (;;) {
        if (!r.idle()) r.frame(), game::keepForReload(r);
        WAIT(0);
    }
}
}  // namespace

void lo_worldoutfits_register_scripts(void) {
    util::log("---- WorldOutfits (PengVIn native) loaded");
    locker_scene::setLog([](const char* line) { util::log("%s", line); });
    lo_register_script(scriptMain);
    lo_register_script(jobs::workerMain);
}
