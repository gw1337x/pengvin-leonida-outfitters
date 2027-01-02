// Wardrobe Studio: names of the timed places. All rights reserved.
// PengVIn port: upstream's opt-in performance monitor ([Log] perf) is built on Windows thread-pool and
// section objects and is left out here. The names stay so the shared sources keep upstream's call sites;
// every wrapper below compiles to the plain call.

#pragma once
#include <windows.h>

#include <cstdint>

#include "main.h"

namespace perf {
enum Place : uint16_t {
    kOwnedTick, kPayout, kUnlockRepair, kUi, kShop, kPagePieces, kPauseRow, kChoiceBox, kSalon, kTattoo,
    kTattooStudio, kRealSalon, kStudio, kVault, kPhone, kStoreStaff, kStaffFiber, kStoreCars,
    kRoom, kRoomAhead, kVest, kTakeOff, kWheelKeep, kWornKits, kListPace, kWardrobeOpen, kViewFix, kRingView,
    kBodyHide, kLashes, kSalonWords, kWearAny, kNoFill, kHolster, kClothesWheel, kAutoAdd,
    kSlotMove, kUpdateCheck, kLoad, kPageStep, kGuestStep, kPageLook, kScanHeaps, kScanNatives,
    kScanScripts, kPagePreload, kPageOpen, kPageTick, kPageCall, kOwnedBuild, kUiFrame,
    kOtherPlugins, kLogLine, kStoreSave, kRoomPlan, kRoomProp, kRoomHelper, kWorker, kEarlyThread,
    kKeys, kHookCarrier, kHookCashBefore, kHookCashAfter, kHookKitStyles, kHookWornStyle,
    kHookKeyState, kHookBodyKits, kHookLookFill, kHookWearAny, kHookGetItem, kHookPageSend,
    kHookLabel, kHookCopySet, kHookKinds, kHookCopyWorn, kHookVestOff, kHookEyeLooks,
    kHookWornPieces, kHookWardrobe, kHookLashes, kHookHolster, kHookSalonWords, kHookRingInfo,
    kHookBone, kHookChild, kHookParent, kHookRoom, kMonitor,
    kPlaces
};

struct Scope {
    explicit Scope(Place) {}
    ~Scope() {}
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// The game's own function behind one of our hooks (ms_abi pointers deduce through F).
template <class F, class... A>
inline decltype(auto) game(Place, F fn, A... a) { return fn(a...); }

inline void load() {}
inline void onKey(DWORD, bool) {}
inline constexpr bool optional() { return true; }
}

#define PERF_TICK(place, call) do { call; } while (0)
