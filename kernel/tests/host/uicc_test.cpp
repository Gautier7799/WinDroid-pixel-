// Checks the card Windows is told about, on the computer that builds the kernel:
//   kernel/tests/host/run.sh
#include <cstdio>

#include "../../src/nt/uicc.hpp"

using namespace pn::uicc;

static int failures = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++failures;                                                  \
        }                                                                \
    } while (0)

static void test_shape() {
    // CellularAPI.dll reads these lengths: a wrong one is a card it cannot use.
    CHECK(sizeof(CardInfo) == 0x160);
    CHECK(sizeof(AppInfo) == 0x144);
    CHECK(offsetof(CardInfo, apps) == 0x18);
    CHECK(offsetof(CardInfo, app) == 0x1C);
}

static void test_card_in_first_slot() {
    const CardInfo card = card_info(0);
    CHECK(card.size == sizeof(CardInfo));
    CHECK(card.params == 0xC);
    CHECK(card.unnamed == 0);  // the original kernel's third word, left at zero here
    CHECK(card.apps == 1);
    CHECK(card.app.size == sizeof(AppInfo));
    CHECK(card.app.params == 3);
    CHECK(card.app.handle == 0x100);
    CHECK(card.app.type == 3);  // USIM

    bool empty = true;
    for (const auto b : card.iccid) empty = empty && b == 0;
    CHECK(empty);  // only a privileged program may read the ICCID, so it is left out, never made up
}

static void test_card_in_second_slot() {
    const CardInfo card = card_info(1);
    CHECK(card.app.handle == 0x101);
    CHECK(card.apps == 1);
}

static void test_handle_names_a_slot() {
    CHECK(slot_of(0x100) == 0);
    CHECK(slot_of(0x101) == 1);
    // Anything else is refused rather than read as a card.
    CHECK(slot_of(0x102) == -1);
    CHECK(slot_of(0) == -1);
    CHECK(slot_of(0xFF) == -1);
    CHECK(slot_of(0xFFFFFFFF) == -1);
}

int main() {
    test_shape();
    test_card_in_first_slot();
    test_card_in_second_slot();
    test_handle_names_a_slot();
    if (failures == 0) std::printf("uicc: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
