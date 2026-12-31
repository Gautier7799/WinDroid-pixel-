#include "phone.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "log.hpp"
#include "nt/motion.hpp"
#include "nt/ril.hpp"
#include "nt/power.hpp"
#include "nt/wifi.hpp"

namespace pn {

bool network_allowed_by_os() {
    if (!win32k::session_active()) return true;
    const Phone& p = phone();
    // This path is used for every guest socket operation. Keep it lock-free: the
    // host updates network_kind whenever Android's default route changes.
    switch (p.network_kind.load(std::memory_order_acquire)) {
        case 0: return false;
        case 1: return p.wifi_os_enabled.load(std::memory_order_acquire);
        case 2: return p.cellular_os_enabled.load(std::memory_order_acquire);
        default: return true;
    }
}

static void decode_hex_field(const char* hex, char* dst, size_t dst_cap) {
    dst[0] = 0;
    if (!hex || !hex[0] || std::strcmp(hex, "-") == 0) return;
    const size_t hlen = std::strlen(hex);
    size_t out = 0;
    for (size_t i = 0; i + 1 < hlen && out + 1 < dst_cap; i += 2) {
        const char pair[3] = {hex[i], hex[i + 1], 0};
        dst[out++] = static_cast<char>(std::strtoul(pair, nullptr, 16));
    }
    dst[out] = 0;
}

static void copy_opt_field(const char* src, char* dst, size_t dst_cap) {
    dst[0] = 0;
    if (!src || !src[0] || std::strcmp(src, "-") == 0) return;
    std::strncpy(dst, src, dst_cap - 1);
    dst[dst_cap - 1] = 0;
}

size_t primary_cellular_slot() {
    Phone& p = phone();
    for (size_t i = 0; i < kMaxSims; ++i)
        if (p.cellular[i].sim_present && p.cellular[i].data_connected) return i;
    for (size_t i = 0; i < kMaxSims; ++i)
        if (p.cellular[i].sim_present) return i;
    return 0;
}

static bool cellular_line(const char* text) {
    Phone& p = phone();
    if (std::strncmp(text, "callres ", 8) == 0) {
        int slot = 0, token = 0;
        char result[8] = {};
        if (std::sscanf(text + 8, "%d %d %7s", &slot, &token, result) == 3)
            ril_host_call_result(static_cast<size_t>(std::max(slot, 0)), static_cast<u32>(token),
                                 std::strcmp(result, "ok") == 0);
        return true;
    }
    if (std::strncmp(text, "call ", 5) == 0) {
        int slot = 0, status = 0;
        if (std::sscanf(text + 5, "%d %d", &slot, &status) == 2)
            ril_host_call_state(static_cast<size_t>(std::max(slot, 0)), static_cast<u32>(status));
        return true;
    }
    if (std::strncmp(text, "toggle ", 7) == 0) {
        const bool on = text[7] != '0';
        const bool prev = p.cellular_os_enabled.exchange(on, std::memory_order_acq_rel);
        if (prev != on) {
            ++p.network;
            ++p.cellular_seq;
            PN_INFO("[phone] cellular OS switch -> %s", on ? "on" : "off");
            p.changed.notify_all();
        }
        return true;
    }
    int slot = 0, sim = 0, svc = 0, data = 0, roaming = 0, bars = 0, dbm = -113, type = 0;
    int bw_khz = 0, channel = -1, pci = -1, ca = 0, emergency = 0;
    char sim_mccmnc[16] = {}, net_mccmnc[16] = {}, country[8] = {}, hex_carrier[128] = {}, hex_sim_name[128] = {};
    char hex_band[48] = {}, snr_tok[16] = {};
    char imsi[16] = {}, iccid[24] = {}, msisdn[24] = {}, smsc[24] = {};
    const int parsed = std::sscanf(
        text, "%d %d %d %d %d %d %d %d %15s %15s %7s %127s %127s %47s %d %d %d %15s %d %d %15s %23s %23s %23s",
        &slot, &sim, &svc, &data, &roaming, &bars, &dbm, &type,
        sim_mccmnc, net_mccmnc, country, hex_carrier, hex_sim_name,
        hex_band, &bw_khz, &channel, &pci, snr_tok, &ca, &emergency,
        imsi, iccid, msisdn, smsc);
    if (parsed < 8) return false;
    if (slot < 0 || static_cast<size_t>(slot) >= kMaxSims) return false;
    CellularState next{};
    next.told = true;
    next.sim_present = sim != 0;
    next.in_service = svc != 0;
    next.data_connected = data != 0;
    next.roaming = roaming != 0;
    next.bars = static_cast<u8>(std::clamp(bars, 0, 4));
    next.dbm = std::clamp(dbm, -156, -31);
    next.radio_type = static_cast<u8>(std::clamp(type, 0, 6));
    copy_opt_field(sim_mccmnc, next.sim_mccmnc, sizeof(next.sim_mccmnc));
    copy_opt_field(net_mccmnc, next.net_mccmnc, sizeof(next.net_mccmnc));
    copy_opt_field(country, next.country, sizeof(next.country));
    decode_hex_field(hex_carrier, next.carrier, sizeof(next.carrier));
    decode_hex_field(hex_sim_name, next.sim_name, sizeof(next.sim_name));
    if (parsed >= 14) decode_hex_field(hex_band, next.band, sizeof(next.band));
    if (parsed >= 15) next.bandwidth_khz = std::clamp(bw_khz, 0, 1'000'000);
    if (parsed >= 16) next.channel = channel >= 0 ? channel : -1;
    if (parsed >= 17) next.pci = (pci >= 0 && pci <= 1007) ? pci : -1;
    if (parsed >= 18 && snr_tok[0] && std::strcmp(snr_tok, "-") != 0) {
        char* end = nullptr;
        const long v = std::strtol(snr_tok, &end, 10);
        if (end != snr_tok && v >= -30 && v <= 50) {
            next.has_snr = true;
            next.snr_db = static_cast<i32>(v);
        }
    }
    if (parsed >= 19) next.carrier_aggregation = ca != 0;
    if (parsed >= 20) next.emergency_only = emergency != 0;
    if (parsed >= 21) copy_opt_field(imsi, next.imsi, sizeof(next.imsi));
    if (parsed >= 22) copy_opt_field(iccid, next.iccid, sizeof(next.iccid));
    if (parsed >= 23) copy_opt_field(msisdn, next.msisdn, sizeof(next.msisdn));
    if (parsed >= 24) copy_opt_field(smsc, next.smsc, sizeof(next.smsc));
    {
        win32k::UserGuard g;
        p.cellular[slot] = next;
        ++p.cellular_seq;
    }
    PN_INFO("[phone] cellular slot=%d sim=%d service=%d emg=%d data=%d roam=%d bars=%u type=%u band=%s bw=%d ca=%d ids=%d/%d/%d/%d",
            slot, next.sim_present, next.in_service, next.emergency_only, next.data_connected,
            next.roaming, next.bars, next.radio_type, next.band[0] ? next.band : "-",
            next.bandwidth_khz, next.carrier_aggregation,
            next.imsi[0] != 0, next.iccid[0] != 0, next.msisdn[0] != 0, next.smsc[0] != 0);
    p.changed.notify_all();
    return true;
}

bool phone_line(const std::string& line) {
    if (line.size() < 2 || line[1] != ' ') return false;
    const char* text = line.c_str() + 2;
    Phone& p = phone();
    switch (line[0]) {
        case 'M':
            motion_line(line);
            return true;
        case 'B': {
            i32 percent, plugged, charging;
            if (std::sscanf(text, "%d %d %d", &percent, &plugged, &charging) == 3) power_battery(percent, plugged, charging);
            return true;
        }
        case 'N': {
            char kind[16] = {};
            std::sscanf(text, "%15s", kind);
            const u8 transport = std::strcmp(kind, "wifi") == 0 ? 1u
                : std::strcmp(kind, "cell") == 0 ? 2u
                : std::strcmp(kind, "none") == 0 ? 0u : 3u;
            win32k::UserGuard g;
            if (line.size() - 2 >= sizeof p.network_line || std::strcmp(p.network_line, text) == 0) return true;
            wifi_new_network(p.network_line, text);
            std::strcpy(p.network_line, text);
            p.network_kind.store(transport, std::memory_order_release);
            ++p.network;
            break;
        }
        case 'Z': {
            win32k::UserGuard g;
            if (line.size() - 2 >= sizeof p.place) return true;
            std::strcpy(p.place, text);
            ++p.zone;
            break;
        }
        case 'W':  // it logs what may be said of it
            if (wifi_line(text)) p.changed.notify_all();
            return true;
        case 'C':  // carrier name stays out of logs
            return cellular_line(text);
        default: return false;
    }
    PN_INFO("[phone] %s", line.c_str());
    p.changed.notify_all();
    return true;
}

}  // namespace pn
