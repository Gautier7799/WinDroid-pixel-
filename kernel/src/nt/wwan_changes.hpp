// Which WWAN state changed since Windows was last told, without any kernel state, so that it can be checked on a
// computer (kernel/tests/host/wwan_changes_test.cpp). WwanSvc asks once and then waits to be told: a SIM, a
// registration or a signal that changes later reaches it only as an indication nobody asked for.
#pragma once
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace pn::wwan_changes {

class Tracker {
public:
    // True the first time, and each time the payload differs from the last one of this adapter and status.
    bool changed(std::size_t slot, std::uint32_t status, const std::vector<std::uint8_t>& payload) {
        auto [it, fresh] = last_.try_emplace({slot, status}, payload);
        if (fresh) return true;
        if (it->second == payload) return false;
        it->second = payload;
        return true;
    }

private:
    std::map<std::pair<std::size_t, std::uint32_t>, std::vector<std::uint8_t>> last_;
};

}  // namespace pn::wwan_changes
