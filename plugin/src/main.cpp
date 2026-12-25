// Wardrobe Studio: Linux/PengVIn entry wiring (replaces Windows DllMain). All rights reserved.
#include "autoadd.h"
#include "bodyhide.h"
#include "boneguard.h"
#include "wearany.h"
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
#include "slotmove.h"
#include "tattoopage.h"
#include "tattoostudio.h"
#include "ui.h"
#include "vest.h"
#include "viewfix.h"
#include "wornkits.h"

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
    perf::load();
    {
        perf::Scope perfScope(perf::kLoad);
        store::load();
        phonehold::load();
        studio::load();
        room::load();
        salon::load();
        choicebox::salon = &salon::open;
        tattoopage::load();
        choicebox::tattoo = &tattoopage::open;
        autoadd::load();
    }
    ws::log("Wardrobe Studio 2.2.0 ready on build %u (PengVIn ABI 1.8, UiKit %s)",
            getGameVersion(), uiVersionString());
    for (;;) {
        PERF_TICK(kOwnedTick, ownedindex::tick());
        PERF_TICK(kPayout, payoutfix::tick());
        PERF_TICK(kUi, ui::tick());
        PERF_TICK(kShop, nativeshop::tick());
        PERF_TICK(kPauseRow, pauseentry::tick());
        PERF_TICK(kChoiceBox, choicebox::tick());
        PERF_TICK(kSalon, salon::tick());
        PERF_TICK(kTattoo, tattoopage::tick());
        PERF_TICK(kTattooStudio, tattoostudio::tick());
        PERF_TICK(kStudio, studio::tick());
        PERF_TICK(kPhone, phonehold::tick());
        PERF_TICK(kRoom, room::tick());
        if (cfg::pages) PERF_TICK(kRoomAhead, room::ahead(choicebox::up() || studio::away() || nativeshop::busy() || salon::busy() || tattoopage::busy()));
        PERF_TICK(kVest, vest::tick());
        PERF_TICK(kTakeOff, takeoff::tick());
        if (perf::optional()) PERF_TICK(kWornKits, wornkits::tick());
        if (perf::optional()) PERF_TICK(kViewFix, viewfix::tick());
        if (perf::optional()) PERF_TICK(kRingView, ringview::tick());
        if (perf::optional()) PERF_TICK(kBodyHide, bodyhide::tick());
        PERF_TICK(kWearAny, wearany::tick());
        if (perf::optional()) PERF_TICK(kNoFill, nofill::tick());
        if (!nativeshop::busy() && !salon::busy() && !tattoopage::busy()) {
            if (perf::optional()) PERF_TICK(kAutoAdd, autoadd::tick());
            if (!autoadd::running() && perf::optional()) PERF_TICK(kSlotMove, slotmove::tick());
        }
        ui::waitFrame();
    }
}

}  // namespace

extern "C" void lo_studio_register_scripts(void) {
    if (instance::claim()) {
        vest::early();
        ringview::early();
        keyboardHandlerRegister(ui::onKey);
    }
    lo_register_script(studioScriptMain);
    lo_register_script(ws::jobs::workerMain);
    for (int i = 0; i < room::kHelpers; ++i) lo_register_script(room::helperMain);
}

extern "C" void lo_studio_on_shutdown(void) {
    ownedindex::onUnload(false);
    boneguard::onUnload(false);
    wearany::onUnload(false);
    wornkits::onUnload(false);
    salon::onUnload(false);
    tattoostudio::onUnload(false);
    tattoopage::onUnload(false);
    nativeshop::onUnload(false);
    vest::onUnload(false);
    takeoff::onUnload(false);
    viewfix::onUnload(false);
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
