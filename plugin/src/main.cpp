// Wardrobe Studio: Linux/PengVIn entry wiring (replaces Windows DllMain). All rights reserved.
#include "autoadd.h"
#include "bodyhide.h"
#include "choicebox.h"
#include "common.h"
#include "config.h"
#include "instance.h"
#include "nativeshop.h"
#include "nofill.h"
#include "ownedindex.h"
#include "pauseentry.h"
#include "payoutfix.h"
#include "phonehold.h"
#include "ringview.h"
#include "room.h"
#include "salon.h"
#include "store.h"
#include "studio.h"
#include "takeoff.h"
#include "tattoopage.h"
#include "ui.h"
#include "vest.h"

namespace pauseentry {
void requestOpen();
}

namespace {

void otherBuild() {
    ws::log("off: made for title build %u (1.0.2.1), this is %u. Nothing is changed",
            ws::kGameBuild, getGameVersion());
    ui::toast("Wardrobe Studio is off: it needs title build 1.0.2.1");
    for (;;) {
        ui::tick();
        ui::waitFrame();
    }
}

void studioScriptMain() {
    if (getGameVersion() != ws::kGameBuild) return otherBuild();
    nativeshop::noteFiber();
    cfg::load();
    store::load();
    phonehold::load();
    studio::load();
    room::load();
    salon::load();
    choicebox::salon = &salon::open;
    tattoopage::load();
    choicebox::tattoo = &tattoopage::open;
    autoadd::load();
    ws::log("Wardrobe Studio 2.1.1 ready on build %u (PengVIn ABI 1.8, UiKit %s)",
            getGameVersion(), uiVersionString());
    for (;;) {
        ownedindex::tick();
        payoutfix::tick();
        ui::tick();
        nativeshop::tick();
        pauseentry::tick();
        choicebox::tick();
        salon::tick();
        tattoopage::tick();
        studio::tick();
        phonehold::tick();
        room::tick();
        if (cfg::pages)
            room::ahead(choicebox::up() || studio::away() || nativeshop::busy() ||
                        salon::busy() || tattoopage::busy());
        vest::tick();
        takeoff::tick();
        ringview::tick();
        bodyhide::tick();
        nofill::tick();
        if (!nativeshop::busy() && !salon::busy() && !tattoopage::busy()) autoadd::tick();
        ui::waitFrame();
    }
}

}  // namespace

extern "C" void lo_studio_register_scripts(void) {
    if (instance::claim()) {
        vest::early();
        keyboardHandlerRegister(ui::onKey);
    }
    lo_register_script(studioScriptMain);
    lo_register_script(ws::jobs::workerMain);
    for (int i = 0; i < room::kHelpers; ++i) lo_register_script(room::helperMain);
}

extern "C" void lo_studio_on_shutdown(void) {
    ownedindex::onUnload(false);
    salon::onUnload(false);
    tattoopage::onUnload(false);
    nativeshop::onUnload(false);
    vest::onUnload(false);
    takeoff::onUnload(false);
    ringview::onUnload(false);
    bodyhide::onUnload(false);
    nofill::onUnload(false);
    keyboardHandlerUnregister(ui::onKey);
    instance::release();
}

extern "C" void lo_studio_request_choicebox(void) { pauseentry::requestOpen(); }

extern "C" bool lo_studio_any_open(void) {
    return choicebox::up() || studio::away() || nativeshop::busy() || salon::busy() ||
           tattoopage::busy();
}
