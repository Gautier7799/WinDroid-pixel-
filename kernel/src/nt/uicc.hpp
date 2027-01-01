// RIL_GetCardInfo's answer, and the handles Windows asks the card by, without any kernel state: so that the shape can
// be checked on a computer (kernel/tests/host/uicc_test.cpp).
//
//   RIL_CARDINFO   u32 size, u32 params, u32 (0), u8 iccid[10], u8 pad[2], u32 apps, RIL_UICCAPPINFO = 0x160 bytes
//   RIL_UICCAPPINFO u32 size, u32 params, u32 handle, u32 type, then room = 0x144 bytes
//
// The shape, the two params words (0xC and 3) and the application type (3, USIM) are the ones the original kernel
// answers with, which is the only evidence there is: they were not read out of CellularAPI.dll here, so the third word
// of RIL_CARDINFO is left at 0 unnamed rather than given a meaning. Nothing is invented — a card is reported only when
// Android says a card is in that slot, and the ICCID is left empty because only a privileged program may read it. The
// handle is this kernel's token for the card, not a number of the card's.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pn::uicc {

// The handle Windows is given for the card in slot 0; the card in slot 1 is one above it.
constexpr std::uint32_t kCard = 0x100u;

constexpr std::uint32_t kSlotCount = 2;

struct AppInfo {
    std::uint32_t size;
    std::uint32_t params;
    std::uint32_t handle;
    std::uint32_t type;
    std::uint8_t rest[0x134];
};

struct CardInfo {
    std::uint32_t size;
    std::uint32_t params;
    std::uint32_t unnamed;  // 0, as the original answers it
    std::uint8_t iccid[10];
    std::uint8_t pad[2];
    std::uint32_t apps;
    AppInfo app;
};

static_assert(sizeof(AppInfo) == 0x144);
static_assert(sizeof(CardInfo) == 0x160);
static_assert(offsetof(CardInfo, apps) == 0x18);
static_assert(offsetof(CardInfo, app) == 0x1C);

// A card in `slot` with its one USIM application. Call it only for a slot Android says a card is in.
inline CardInfo card_info(std::uint32_t slot) {
    CardInfo card{};
    card.size = sizeof(card);
    card.params = 0xCu;  // as the original answers it
    card.apps = 1u;
    card.app.size = sizeof(card.app);
    card.app.params = 3u;  // as the original answers it
    card.app.handle = kCard + slot;
    card.app.type = 3u;  // USIM
    return card;
}

// The slot a handle names, or -1 when it names no card this kernel handed out.
inline int slot_of(std::uint32_t handle) {
    const std::uint32_t slot = handle - kCard;
    return handle >= kCard && slot < kSlotCount ? static_cast<int>(slot) : -1;
}

}  // namespace pn::uicc
