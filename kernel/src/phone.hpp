// What Android tells of the phone, by lines from the app (win32k/host.cpp). The battery is in nt/power.cpp.
//
//   B <percent> <plugged 0|1> <charging 0|1>    the battery; -1 percent: there is none
//   N <kind> <metered 0|1> <validated 0|1> <interface or -> <change>    the network; any other line than the last one means
//                                               that addresses may have changed, too
//   W <on 0|1> {<used 0|1> <security> <dBm> <MHz> <name>}...    Wi-Fi: the networks around, and which of them Android uses.
//                                               Security: 0 none, 1 a password, 2 accounts; the name in hexadecimal digits
//   W back                                      Android's panel of networks (W panel, host.cpp) is closed, or was not opened
//   C <slot 0|1> <sim 0|1> <in_service 0|1> <data 0|1> <roaming 0|1> <bars 0..4> <dBm> <type 0..6>
//       <sim_mccmnc or -> <net_mccmnc or -> <country or -> <carrier_hex or -> <sim_name_hex or ->
//       [<band_hex or -> <bw_khz> <channel> <pci> <snr_db or -> <ca 0|1> <emergency 0|1>
//        [<imsi or -> <iccid or -> <msisdn or -> <smsc or ->]]
//                                               Per-SIM status & RF band from Android (up to 2 slots, modeled on Droidmony).
//                                               The subscriber identifiers are the last four and optional: `-` means
//                                               Android did not give that one to the app. They are never logged.
//   C toggle <0|1>                              OS/UI cellular data switch
//   C callres <slot> <token> ok|fail            Android took, or refused, the dial/answer/hang-up sent as
//                                               `s C dial|answer|hangup <slot> <token> [number]` (nt/ril.cpp)
//   C call <slot> <3|4|5>                       Android's Telecom: ringing, off the hook, no call any more
//   Z <place>                                   the time zone, as Europe/Berlin; again when the clock was set
#pragma once
#include <string>

#include "win32k/session.hpp"

namespace pn {

static constexpr size_t kMaxSims = 2;

struct CellularState {
    bool told = false;
    bool sim_present = false;
    bool in_service = false;
    bool emergency_only = false;
    bool data_connected = false;
    bool roaming = false;
    bool carrier_aggregation = false;
    bool has_snr = false;
    u8 bars = 0;         // 0..4
    u8 radio_type = 0;   // 0=none, 1=GPRS, 2=EDGE, 3=UMTS, 4=HSPA, 5=LTE, 6=NR
    i32 dbm = -113;
    i32 bandwidth_khz = 0;
    i32 channel = -1;    // EARFCN / NR-ARFCN / UARFCN / ARFCN
    i32 pci = -1;
    i32 snr_db = 0;
    char sim_mccmnc[16] = {};
    char net_mccmnc[16] = {};
    char country[8] = {};
    char carrier[64] = {};
    char sim_name[64] = {};
    char band[24] = {};
    // As Android reported them; empty when it would not give that identifier to an ordinary app.
    char imsi[16] = {};
    char iccid[24] = {};
    char msisdn[24] = {};
    char smsc[24] = {};
};

// The session's; the user lock guards the texts.
struct Phone {
    win32k::ShmEvent changed;       // one of those below
    std::atomic<u32> network{0}, zone{0}, cellular_seq{0};  // how often there was news
    std::atomic<u8> network_kind{0};  // 0=none, 1=wifi, 2=cell, 3=other; lock-free gate for guest sockets
    std::atomic<u32> neighbours{0};  // how often a process saw the gateway's hardware address for the first time (nt/nsi.cpp)
    std::atomic<u32> v6_silent{0};   // `network` + 1 if IPv6 gives no answer in that one (nt/addrsort.cpp)
    std::atomic<u32> zone_told{0};  // the news of the zone that a process has told Windows' programs
    std::atomic<bool> wifi_os_enabled{true};
    std::atomic<bool> cellular_os_enabled{true};
    char network_line[128] = {}, place[64] = {};
    CellularState cellular[kMaxSims]{};
};
inline Phone& phone() { return win32k::shared_state<Phone>(win32k::SLOT_PHONE); }

// Returns the active data slot, else the first present SIM slot, else 0. Caller must hold UserGuard.
size_t primary_cellular_slot();

// True when Windows OS allows outbound traffic over Android's current default network.
bool network_allowed_by_os();

// For the session's host. False: not such a line.
bool phone_line(const std::string& line);

}  // namespace pn
