#include <cstdio>
#include <cstdlib>

#include "../../src/nt/wwan_changes.hpp"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "wwan_changes: line %d\n", __LINE__); std::exit(1); } } while (0)

int main() {
    pn::wwan_changes::Tracker t;
    const std::vector<std::uint8_t> no_sim{2}, ready{1};
    CHECK(t.changed(0, 10, no_sim));    // Windows learns the first state
    CHECK(!t.changed(0, 10, no_sim));   // nothing new, nothing sent
    CHECK(t.changed(0, 10, ready));     // the SIM appears
    CHECK(t.changed(1, 10, ready));     // the other adapter is separate
    CHECK(t.changed(0, 11, ready));     // and so is another status
    CHECK(t.changed(0, 10, no_sim));    // the SIM is taken out again
    std::puts("wwan_changes: all checks passed");
}
