// Wardrobe Studio: Linux/PengVIn entry wiring (replaces Windows DllMain). All rights reserved.
#include "autoadd.h"
#include "bodyhide.h"
#include "boneguard.h"
#include "choicebox.h"
#include "clotheswheel_tick.h"
#include "common.h"
#include "config.h"
#include "eyelooks.h"
#include "holster.h"
#include "homewardrobe.h"
#include "instance.h"
#include "lashsource.h"
#include "listpace.h"
#include "nativeshop.h"
#include "nofill.h"
#include "ownedindex.h"
#include "pagemarks.h"
#include "pauseentry.h"
#include "payoutfix.h"
#include "phonehold.h"
#include "realsalon.h"
#include "ringview.h"
#include "room.h"
#include "salon.h"
#include "salonwords.h"
#include "slotmove.h"
#include "store.h"
#include "storecars.h"
#include "storestaff.h"
#include "studio.h"
#include "takeoff.h"
#include "tattoopage.h"
#include "tattoostudio.h"
#include "ui.h"
#include "unlockrepair.h"
#include "updatecheck.h"
#include "vaultbuy.h"
#include "vest.h"
#include "viewfix.h"
#include "wardrobeopen.h"
#include "wearany.h"
#include "wheelkeep.h"
#include "wornkits.h"

namespace pauseentry {
void requestOpen();
}

namespace {

void otherBuild() {
    ws::log("off: made for title build %u (1.0.2.1), this is %u. Nothing is changed",
            ws::kGameBuild, getGameVersion());
    ui::toast("Leonida Outfitters is off: it needs title build 1.0.2.1");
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
        storecars::load();
        storestaff::load();
        if (cfg::vaultWatches || cfg::storeGoods) vaultbuy::load();
        studio::load();
        room::load();
        salon::load();
        choicebox::salon = &salon::open;
        tattoopage::load();
        choicebox::tattoo = &tattoopage::open;
        autoadd::load();
        pagemarks::load();
        updatecheck::start();
    }
    ws::log("Leonida Outfitters 2.4.2 ready on build %u (PengVIn ABI 1.8, UiKit %s)",
            getGameVersion(), uiVersionString());
    for (;;) {
        PERF_TICK(kOwnedTick, ownedindex::tick());
        PERF_TICK(kPayout, payoutfix::tick());
        PERF_TICK(kUnlockRepair, unlockrepair::tick());
        PERF_TICK(kUi, ui::tick());
        PERF_TICK(kShop, nativeshop::tick());
        PERF_TICK(kPagePieces, pagemarks::tick(nativeshop::busy()));
        PERF_TICK(kPauseRow, pauseentry::tick());
        PERF_TICK(kChoiceBox, choicebox::tick());
        PERF_TICK(kSalon, salon::tick());
        PERF_TICK(kTattoo, tattoopage::tick());
        PERF_TICK(kRealSalon, realsalon::tick());
        PERF_TICK(kTattooStudio, tattoostudio::tick());
        PERF_TICK(kStudio, studio::tick());
        PERF_TICK(kVault, vaultbuy::tick());
        PERF_TICK(kPhone, phonehold::tick());
        PERF_TICK(kStoreStaff, storestaff::tick());
        PERF_TICK(kRoom, room::tick());
        if (cfg::pages) {
            PERF_TICK(kRoomAhead,
                      room::ahead(choicebox::up() || studio::away() || nativeshop::busy() ||
                                  homewardrobe::busy() || salon::busy() || tattoopage::busy()));
        }
        PERF_TICK(kUpdateCheck, updatecheck::tick());
        PERF_TICK(kVest, vest::tick());
        PERF_TICK(kTakeOff, takeoff::tick());
        PERF_TICK(kWheelKeep, wheelkeep::tick());
        if (perf::optional()) PERF_TICK(kWornKits, wornkits::tick());
        PERF_TICK(kListPace, listpace::tick());
        PERF_TICK(kWardrobeOpen, wardrobeopen::tick());
        PERF_TICK(kViewFix, viewfix::tick(salon::busy(), cfg::realSalonViews));
        if (perf::optional()) PERF_TICK(kRingView, ringview::tick());
        if (perf::optional()) PERF_TICK(kBodyHide, bodyhide::tick());
        PERF_TICK(kLashes, lashsource::tick());
        PERF_TICK(kSalonWords, salonwords::tick());
        PERF_TICK(kWearAny, wearany::tick());
        if (perf::optional()) PERF_TICK(kNoFill, nofill::tick());
        PERF_TICK(kHolster, holster::tick());
        PERF_TICK(kClothesWheel, clotheswheel::tick());
        if (!nativeshop::busy() && !homewardrobe::busy() && !salon::busy() && !tattoopage::busy()) {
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
        eyelooks::early();
        ringview::early();
        keyboardHandlerRegister(ui::onKey);
    }
    lo_register_script(studioScriptMain);
    lo_register_script(ws::jobs::workerMain);
    lo_register_script(storestaff::fiberMain);
    lo_register_script(storecars::fiberMain);
    for (int i = 0; i < room::kHelpers; ++i) lo_register_script(room::helperMain);
}

extern "C" void lo_studio_on_shutdown(void) {
    storestaff::onUnload(false);
    wheelkeep::onUnload(false);
    clotheswheel::onUnload(false);
    eyelooks::onUnload(false);
    ownedindex::onUnload(false);
    boneguard::onUnload(false);
    wearany::onUnload(false);
    wornkits::onUnload(false);
    wardrobeopen::onUnload(false);
    listpace::unload();
    lashsource::onUnload(false);
    holster::onUnload(false);
    salonwords::onUnload(false);
    salon::onUnload(false);
    realsalon::onUnload(false);
    tattoostudio::onUnload(false);
    tattoopage::onUnload(false);
    pagemarks::onUnload(false);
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
    return choicebox::up() || studio::away() || nativeshop::busy() || homewardrobe::busy() ||
           salon::busy() || tattoopage::busy();
}
