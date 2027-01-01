#include "ril.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "../log.hpp"
#include "../phone.hpp"
#include "../vm.hpp"
#include "../win32k/host.hpp"
#include "afd.hpp"
#include "call_lines.hpp"
#include "uicc.hpp"

namespace pn {

namespace {

constexpr u32 kNotifySlotInfoChanged = 0x10000104u;
constexpr u32 kNotifyRegStatusChanged = 0x1000010Du;
constexpr u32 kNotifySignalQuality = 0x10000114u;
constexpr u32 kNotifyCallProgressInfo = 0x10000118u;

#pragma pack(push, 1)
struct RilAccessTechnology {
    u32 cbSize;
    u32 dwParams;
    u32 dwSystemType;
    u32 kindUnion;
};
static_assert(sizeof(RilAccessTechnology) == 0x10);

struct RilOperatorNames {
    u32 cbSize;
    u32 dwParams;
    u32 dwSystemType;
    char16_t wszLongName[32];
    char16_t wszShortName[16];
    char16_t wszNumName[16];
    char16_t wszCountryCode[8];
};
static_assert(sizeof(RilOperatorNames) == 0x9C);

struct RilNetworkCode {
    u32 cbSize;
    u32 dwParams;
    u32 dwExecutor;
    u32 dwMCC;
    u32 dwMNC;
    u32 dwSID;
    u32 dwNID;
    u32 dwRI;
};
static_assert(sizeof(RilNetworkCode) == 0x20);

struct RilRegStatusInfo {
    u32 cbSize;
    u32 dwParams;
    u32 dwExecutor;
    u32 hUiccApp;
    u32 dwRegStatus;
    RilAccessTechnology ratAccessTechnology;
    u32 dwSystemCaps;
    u32 dwRegRejectReason;
    RilOperatorNames ronCurrentOperator;
    u32 dwVoiceDomain;
    RilNetworkCode rncNetworkCode;
};
static_assert(sizeof(RilRegStatusInfo) == 0xEC);

struct RilSignalQuality {
    u32 cbSize;
    u32 dwParams;
    u32 dwExecutor;
    u32 dwSystemType;
    i32 nNumSignalBars;
    i32 nSignalStrength;
    i32 nSNRStrength;
};
static_assert(sizeof(RilSignalQuality) == 0x1C);

// RILADDRESS as CellularAPI.dll reads it (0x1800528b0 hands back 0x210 B).
struct RilAddress {
    u32 cbSize;
    u32 dwParams;
    u32 dwType;
    u32 dwNumPlan;
    char16_t wszAddress[256];
};
static_assert(sizeof(RilAddress) == 0x210);

// RILCALLINFO_V2 as CellularAPI.dll reads it (0x65C B).
struct RilCallInfoV2 {
    u32 cbSize;
    u32 dwParams;
    u32 dwExecutor;
    u32 dwID;
    u32 dwDirection;
    u32 dwStatus;
    u32 dwType;
    u32 dwMultiparty;
    RilAddress raAddress;
    u8 rest[0x65C - 0x230];
};
static_assert(sizeof(RilCallInfoV2) == 0x65C);
#pragma pack(pop)

// A RIL request that can only be answered once Android has acted: the host does it and answers by a line.
struct PendingHost {
    call_lines::Action kind = call_lines::Action::kDial;
    u32 cmd_id = 0;
    u64 ctx = 0;
    u32 exec = 0;
    RilAddress addr{};
};

struct RilState {
    std::mutex mu;
    std::deque<std::vector<u8>> replies;
    bool slot_info_sent = false;
    bool enum_done = false;
    bool notify_slot = false;
    bool has_last_slots = false;
    u32 last_slots[5] = {};
    u32 last_slots_len = 0;
    bool notify_reg = false;
    bool notify_sig = false;
    bool has_last_reg[kMaxSims] = {};
    bool has_last_sq[kMaxSims] = {};
    RilRegStatusInfo last_reg[kMaxSims]{};
    RilSignalQuality last_sq[kMaxSims]{};
    std::map<u32, PendingHost> pending;  // token -> the request the host has not answered yet
    u32 call_seq = 0;
    u32 call_id = 0;
    bool call_active = false;
    u32 call_exec = 0;
    u32 call_status = 0;
    u32 call_direction = 0;  // RILCALLDIRECTION: 1 incoming, 2 outgoing
    RilAddress call_addr{};
    u32 last_cellular_seq = 0;

};

// One count for all handles: Android's answer names only the token, so two handles must never share one.
std::atomic<u32> g_next_token{0};

// Every open \Device\PntRil handle, so that a line from the host can reach the one Windows reads.
std::mutex g_states_mu;
std::vector<std::weak_ptr<RilState>> g_states;

void register_state(const std::shared_ptr<RilState>& st) {
    std::lock_guard lk(g_states_mu);
    g_states.erase(std::remove_if(g_states.begin(), g_states.end(),
                                  [](const std::weak_ptr<RilState>& w) { return w.expired(); }),
                   g_states.end());
    g_states.push_back(st);
}

#pragma pack(push, 1)
struct RilReqHeader {
    u32 type;     // 3 = request
    u32 cmd_id;
    u64 context;
};

struct RilRespHeader {
    u32 type;        // 4 = response
    u32 result_code; // 1 = RIL_RESULT_OK, 2 = RIL_RESULT_ERROR
    u32 cmd_id;
    u64 context;
};
struct RilNotifyHeader {
    u32 type;        // 5 = notification
    u32 notify_code;
};
#pragma pack(pop)

void watch_phone_changes() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            Phone& p = phone();
            for (u32 seq = p.changed.seq;;) {
                p.changed.wait(seq, 3'600'000);
                seq = p.changed.seq;
                retry_io();
            }
        }).detach();
    });
}

u32 copy_utf8_to_u16(const char* src, char16_t* dst, size_t dst_cap) {
    if (!dst_cap) return 0;
    size_t out = 0;
    const auto* s = reinterpret_cast<const unsigned char*>(src ? src : "");
    while (*s && out + 1 < dst_cap) {
        u32 cp = 0;
        if (*s < 0x80) {
            cp = *s++;
        } else if ((*s & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
            cp = ((s[0] & 0x1Fu) << 6) | (s[1] & 0x3Fu);
            s += 2;
        } else if ((*s & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
            cp = ((s[0] & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
            s += 3;
        } else if ((*s & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
            cp = ((s[0] & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
            s += 4;
        } else {
            ++s;
            continue;
        }
        if (cp <= 0xFFFFu) {
            dst[out++] = static_cast<char16_t>(cp);
        } else if (out + 2 < dst_cap) {
            cp -= 0x10000u;
            dst[out++] = static_cast<char16_t>(0xD800u + (cp >> 10));
            dst[out++] = static_cast<char16_t>(0xDC00u + (cp & 0x3FFu));
        } else {
            break;
        }
    }
    dst[out] = 0;
    return static_cast<u32>(out);
}

bool parse_mcc_mnc(const char* plmn, u32& mcc, u32& mnc) {
    if (!plmn) return false;
    const size_t n = std::strlen(plmn);
    if (n < 5 || n > 6) return false;
    for (size_t i = 0; i < n; ++i) {
        if (plmn[i] < '0' || plmn[i] > '9') return false;
    }
    char mcc_s[4] = {plmn[0], plmn[1], plmn[2], 0};
    mcc = static_cast<u32>(std::strtoul(mcc_s, nullptr, 10));
    mnc = static_cast<u32>(std::strtoul(plmn + 3, nullptr, 10));
    return true;
}

u32 ril_system_type(const CellularState& cs) {
    if (!cs.in_service && !cs.emergency_only) return 0u;
    switch (cs.radio_type) {
        case 1:
        case 2: return 0x04u;  // RIL_SYSTEMTYPE_GSM
        case 3:
        case 4: return 0x08u;  // RIL_SYSTEMTYPE_UMTS
        case 5:
        case 6: return 0x10u;  // RIL_SYSTEMTYPE_LTE (W10M has no distinct NR system type)
        default: return 0u;
    }
}

void build_reg_status(u32 exec, const CellularState& cs, bool radio_on, RilRegStatusInfo& out) {
    std::memset(&out, 0, sizeof(out));
    out.cbSize = sizeof(out);
    out.dwExecutor = exec;
    out.hUiccApp = 0x100u + exec;

    const u32 sys = radio_on ? ril_system_type(cs) : 0u;
    // RILREGSTAT (rilapitypes.h): UNKNOWN=0, UNREGISTERED=1, HOME=2, ATTEMPTING=3, DENIED=4, ROAMING=5, ROAMING_DOMESTIC=6.
    if (!radio_on || !cs.sim_present) {
        out.dwRegStatus = 1u;
    } else if (cs.in_service) {
        out.dwRegStatus = cs.roaming ? 5u : 2u;
    } else {
        out.dwRegStatus = 1u;
    }

    // RIL_PARAM_REGSI_* (9 fields in RILREGSTATUSINFO order).
    u32 params = 0x01u | 0x02u | 0x04u | 0x10u | 0x20u | 0x80u;
    out.ratAccessTechnology.cbSize = sizeof(out.ratAccessTechnology);
    if (sys) {
        out.ratAccessTechnology.dwParams = 0x01u;
        out.ratAccessTechnology.dwSystemType = sys;
        params |= 0x08u;
    }
    out.dwSystemCaps = (radio_on && cs.in_service) ? 1u : 0u;  // RIL_SYSTEMCAPS_VOICEDATA = 1
    out.dwRegRejectReason = 0u;
    out.dwVoiceDomain = (radio_on && cs.in_service) ? 1u : 0u;  // RIL_VOICE_DOMAIN_3GPP = 1

    const char* plmn = cs.net_mccmnc[0] ? cs.net_mccmnc : cs.sim_mccmnc;
    out.ronCurrentOperator.cbSize = sizeof(out.ronCurrentOperator);
    u32 on_params = 0u;
    if (cs.in_service && radio_on) {
        if (cs.carrier[0]) {
            copy_utf8_to_u16(cs.carrier, out.ronCurrentOperator.wszLongName, std::size(out.ronCurrentOperator.wszLongName));
            copy_utf8_to_u16(cs.carrier, out.ronCurrentOperator.wszShortName, std::size(out.ronCurrentOperator.wszShortName));
            on_params |= 0x01u | 0x02u;  // LONGNAME | SHORTNAME
        }
        if (plmn[0]) {
            copy_utf8_to_u16(plmn, out.ronCurrentOperator.wszNumName, std::size(out.ronCurrentOperator.wszNumName));
            on_params |= 0x04u;  // NUMNAME
        }
        if (cs.country[0]) {
            copy_utf8_to_u16(cs.country, out.ronCurrentOperator.wszCountryCode, std::size(out.ronCurrentOperator.wszCountryCode));
            on_params |= 0x08u;  // COUNTRY_CODE
        }
        if (sys) {
            out.ronCurrentOperator.dwSystemType = sys;
            on_params |= 0x10u;  // SYSTEMTYPE
        }
        if (on_params) {
            out.ronCurrentOperator.dwParams = on_params;
            params |= 0x40u;  // CURRENTOPERATOR
        }
    }

    out.rncNetworkCode.cbSize = sizeof(out.rncNetworkCode);
    out.rncNetworkCode.dwExecutor = exec;
    u32 nc_params = 0x01u;  // EXECUTOR
    u32 mcc = 0, mnc = 0;
    if (cs.in_service && radio_on && parse_mcc_mnc(plmn, mcc, mnc)) {
        out.rncNetworkCode.dwMCC = mcc;
        out.rncNetworkCode.dwMNC = mnc;
        nc_params |= 0x02u | 0x04u;  // MCC | MNC
        params |= 0x100u;  // NETWORKCODE
    }
    out.rncNetworkCode.dwParams = nc_params;
    out.dwParams = params;
}

void build_signal_quality(u32 exec, const CellularState& cs, bool radio_on, RilSignalQuality& out) {
    const u32 sys = radio_on ? ril_system_type(cs) : 0u;
    const u32 params = 0x07u | (cs.has_dbm ? 0x08u : 0u) | (cs.has_snr ? 0x10u : 0u);
    out = {
        sizeof(out),
        params,
        exec,
        sys,
        radio_on && (cs.in_service || cs.emergency_only) ? static_cast<i32>(cs.bars) : 0,
        radio_on && (cs.in_service || cs.emergency_only) && cs.has_dbm ? cs.dbm : 0,
        radio_on && cs.has_snr ? cs.snr_db : 0,
    };
}

void build_call_info(u32 exec, u32 call_id, u32 direction, u32 status, const RilAddress& addr, RilCallInfoV2& out) {
    std::memset(&out, 0, sizeof(out));
    out.cbSize = sizeof(out);
    // RIL_PARAM_CI_EXECUTOR..RIL_PARAM_CI_ADDRESS (bits 0..6 = 0x7F).
    out.dwParams = 0x7Fu;
    out.dwExecutor = exec;
    out.dwID = call_id;
    out.dwDirection = direction;  // 1 = RIL_CALLDIR_INCOMING, 2 = RIL_CALLDIR_OUTGOING
    out.dwStatus = status;        // 2 NEW_OUTGOING, 3 INCOMING, 4 CONNECTED, 5 DISCONNECTED
    out.dwType = 2u;              // 1-based RIL_CALLTYPE_VOICE
    out.dwMultiparty = 1u;        // 1-based RIL_CALL_SINGLEPARTY
    out.raAddress = addr;
    out.raAddress.cbSize = sizeof(out.raAddress);
    if (!out.raAddress.dwParams) out.raAddress.dwParams = 0x07u;
}

// The digits of the address Windows asked to dial, as the tested header keeps them.
std::string dial_digits(const RilAddress& addr) { return call_lines::dial_digits(addr.wszAddress, std::size(addr.wszAddress)); }

std::vector<std::shared_ptr<RilState>> open_states() {
    std::vector<std::shared_ptr<RilState>> out;
    std::lock_guard lk(g_states_mu);
    for (auto& w : g_states)
        if (auto st = w.lock()) out.push_back(st);
    return out;
}

void push_reply(RilState& st, u32 result_code, u32 cmd_id, u64 ctx, const void* payload = nullptr, size_t plen = 0) {
    std::vector<u8> msg(sizeof(RilRespHeader) + plen);
    RilRespHeader hdr{4, result_code, cmd_id, ctx};
    std::memcpy(msg.data(), &hdr, sizeof(hdr));
    if (payload && plen) std::memcpy(msg.data() + sizeof(hdr), payload, plen);
    std::lock_guard lk(st.mu);
    st.replies.push_back(std::move(msg));
}

void push_notify_locked(RilState& st, u32 notify_code, const void* payload = nullptr, size_t plen = 0) {
    std::vector<u8> msg(sizeof(RilNotifyHeader) + plen);
    RilNotifyHeader hdr{5, notify_code};
    std::memcpy(msg.data(), &hdr, sizeof(hdr));
    if (payload && plen) std::memcpy(msg.data() + sizeof(hdr), payload, plen);
    st.replies.push_back(std::move(msg));
}

void queue_live_updates_locked(RilState& st) {
    if (!st.enum_done || (!st.notify_slot && !st.notify_reg && !st.notify_sig)) return;
    const u32 seq = phone().cellular_seq.load(std::memory_order_acquire);
    if (seq == st.last_cellular_seq && (st.has_last_slots || !st.notify_slot) &&
        (st.has_last_reg[0] || !st.notify_reg) && (st.has_last_sq[0] || !st.notify_sig)) return;
    st.last_cellular_seq = seq;

    std::array<CellularState, kMaxSims> snap{};
    bool slot1_active = false;
    {
        win32k::UserGuard g;
        for (size_t i = 0; i < kMaxSims; ++i) snap[i] = phone().cellular[i];
        slot1_active = snap[1].told && snap[1].sim_present;
    }
    if (st.notify_slot) {
        const bool sim0 = snap[0].sim_present;
        const bool sim1 = snap[1].sim_present;
        u32 slots[5]{};
        u32 byte_len = 0;
        if (slot1_active) {
            slots[0] = 20u; slots[1] = 3u; slots[2] = 2u;
            slots[3] = sim0 ? 5u : 3u;
            slots[4] = sim1 ? 5u : 3u;
            byte_len = 20u;
        } else {
            slots[0] = 16u; slots[1] = 3u; slots[2] = 1u;
            slots[3] = sim0 ? 5u : 3u;
            slots[4] = 0u;
            byte_len = 16u;
        }
        if (!st.has_last_slots || st.last_slots_len != byte_len ||
            std::memcmp(slots, st.last_slots, byte_len) != 0) {
            std::memcpy(st.last_slots, slots, byte_len);
            st.last_slots_len = byte_len;
            st.has_last_slots = true;
            push_notify_locked(st, kNotifySlotInfoChanged, slots, byte_len);
            PN_INFO("[ril] push SLOTINFOCHANGED (sim0=%d sim1=%d bytes=%u)", sim0, sim1, byte_len);
        }
    }
    const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
    const u32 count = slot1_active ? 2u : 1u;
    for (u32 exec = 0; exec < count; ++exec) {
        if (st.notify_reg) {
            RilRegStatusInfo reg{};
            build_reg_status(exec, snap[exec], radio_on, reg);
            if (!st.has_last_reg[exec] || std::memcmp(&reg, &st.last_reg[exec], sizeof(reg)) != 0) {
                st.last_reg[exec] = reg;
                st.has_last_reg[exec] = true;
                push_notify_locked(st, kNotifyRegStatusChanged, &reg, sizeof(reg));
                PN_INFO("[ril] push REGSTATUSCHANGED exec=%u status=%u sys=0x%x",
                        exec, reg.dwRegStatus, reg.ratAccessTechnology.dwSystemType);
            }
        }
        if (st.notify_sig) {
            RilSignalQuality sq{};
            build_signal_quality(exec, snap[exec], radio_on, sq);
            if (!st.has_last_sq[exec] || std::memcmp(&sq, &st.last_sq[exec], sizeof(sq)) != 0) {
                st.last_sq[exec] = sq;
                st.has_last_sq[exec] = true;
                push_notify_locked(st, kNotifySignalQuality, &sq, sizeof(sq));
                PN_INFO("[ril] push SIGNALQUALITY exec=%u bars=%d sys=0x%x",
                        exec, sq.nNumSignalBars, sq.dwSystemType);
            }
        }
    }
}

// Whether the app last said a card is in a slot: the same answer slot enumeration gives Windows.
bool slot_has_card(u32 slot) {
    if (slot >= uicc::kSlotCount) return false;
    win32k::UserGuard g;
    return phone().cellular[slot].sim_present;
}

void fill_slot_info(u32 (&slots)[5], u32& byte_len, bool& sim0, bool& sim1, bool& slot1_present) {
    {
        win32k::UserGuard g;
        sim0 = phone().cellular[0].sim_present;
        sim1 = phone().cellular[1].sim_present;
        slot1_present = phone().cellular[1].told && sim1;
    }
    // Verified directly from CellularAPI.dll (0x180069164 & 0x180069230):
    // CUICC is created ONLY when dwSlotState == 5 (1-based: 5 = ACTIVE, 4 = NOT_READY, 3 = EMPTY).
    if (slot1_present) {
        slots[0] = 20u; slots[1] = 3u; slots[2] = 2u;
        slots[3] = sim0 ? 5u : 3u;
        slots[4] = sim1 ? 5u : 3u;
        byte_len = 20u;
    } else {
        slots[0] = 16u; slots[1] = 3u; slots[2] = 1u;
        slots[3] = sim0 ? 5u : 3u;
        slots[4] = 0u;
        byte_len = 16u;
    }
}

}  // namespace

std::shared_ptr<File> ril_open(const std::u16string& device) {
    if (device != u"PNTRIL") return nullptr;
    watch_phone_changes();
    auto f = std::make_shared<File>();
    f->dev = Device::Ril;
    f->state = std::make_shared<RilState>();
    register_state(std::static_pointer_cast<RilState>(f->state));
    PN_INFO("[ril] opened virtual RIL device");
    return f;
}

NTSTATUS ril_read(Call& c, const std::shared_ptr<File>& f, u64 buf, u32 len) {
    return submit_io(c, f, 0, [w = std::weak_ptr<File>(f), buf, len](NTSTATUS& s, u64& info, NTSTATUS end) {
        auto file = w.lock();
        if (end || !file) return s = end ? end : 0xC0000120, true;
        auto& st = *std::static_pointer_cast<RilState>(file->state);
        std::lock_guard lk(st.mu);
        if (st.replies.empty()) queue_live_updates_locked(st);
        if (st.replies.empty()) return false;
        const auto& m = st.replies.front();
        const u32 n = std::min<u32>(len, static_cast<u32>(m.size()));
        if (n) std::memcpy(gp<void>(buf), m.data(), n);
        info = n;
        s = len < m.size() ? st::BUFFER_OVERFLOW : st::SUCCESS;
        st.replies.pop_front();
        return true;
    });
}

NTSTATUS ril_write(Call& c, const std::shared_ptr<File>& f, u64 buf, u32 len) {
    if (len < sizeof(RilReqHeader)) return st::INVALID_PARAMETER;
    RilReqHeader req{};
    std::memcpy(&req, gp<void>(buf), sizeof(req));
    const u32 plen = len - static_cast<u32>(sizeof(RilReqHeader));
    u32 p0 = 0, p1 = 0, p2 = 0;
    if (plen >= 4) std::memcpy(&p0, gp<u8>(buf) + sizeof(RilReqHeader), 4);
    if (plen >= 8) std::memcpy(&p1, gp<u8>(buf) + sizeof(RilReqHeader) + 4, 4);
    if (plen >= 12) std::memcpy(&p2, gp<u8>(buf) + sizeof(RilReqHeader) + 8, 4);
    if (req.cmd_id != 3) {
        PN_INFO("[ril] req type=%u cmd=%u (0x%x) plen=%u p=[0x%x, 0x%x, 0x%x] ctx=0x%llx",
                req.type, req.cmd_id, req.cmd_id, plen, p0, p1, p2,
                static_cast<unsigned long long>(req.context));
    }
    auto& st = *std::static_pointer_cast<RilState>(f->state);

    switch (req.cmd_id) {
        case 3: {  // RIL_EnableNotifications(p0=1, p1=notify_code)
            push_reply(st, 1, req.cmd_id, req.context);
            std::lock_guard lk(st.mu);
            if (p1 == kNotifySlotInfoChanged) {
                st.notify_slot = true;
                if (st.enum_done && !st.slot_info_sent) {
                    u32 slots[5]{};
                    u32 blen = 0;
                    bool sim0 = false, sim1 = false, slot1_present = false;
                    fill_slot_info(slots, blen, sim0, sim1, slot1_present);
                    st.slot_info_sent = true;
                    std::memcpy(st.last_slots, slots, blen);
                    st.last_slots_len = blen;
                    st.has_last_slots = true;
                    PN_INFO("[ril] push RIL_NOTIFY_SLOTINFOCHANGED (sim0=%d sim1=%d blen=%u)", sim0, sim1, blen);
                    push_notify_locked(st, kNotifySlotInfoChanged, slots, blen);
                }
                queue_live_updates_locked(st);
            } else if (p1 == kNotifyRegStatusChanged) {
                st.notify_reg = true;
                queue_live_updates_locked(st);
            } else if (p1 == kNotifySignalQuality) {
                st.notify_sig = true;
                queue_live_updates_locked(st);
            }
            break;
        }
        case 4:  // RIL_DisableNotifications
        case 10: // RIL_SetNotificationFilterState
        case 17: // RIL_WatchUiccFileChange
        case 38: // RIL_SetExecutorConfig
        case 40: // RIL_SetSystemSelectionPrefs
            push_reply(st, 1, req.cmd_id, req.context);
            break;
        case 5: {  // RIL_GetDriverVersion -> u32 (major << 16) | minor
            u32 ver = 0x00020000u;  // RIL v2.0
            push_reply(st, 1, req.cmd_id, req.context, &ver, sizeof(ver));
            break;
        }
        case 6: {  // RIL_GetDevCaps(dwCapsType = p0)
            if (p0 == 5) {  // RIL_CAPSTYPE_RADIOCONFIGURATION: u32 count + 16-byte entries
                bool slot1_told = false;
                {
                    win32k::UserGuard g;
                    slot1_told = phone().cellular[1].told && phone().cellular[1].sim_present;
                }
                // Verified from CellularAPI.dll (0x18004d560..0x18004d5a0):
                // entry = { u32 config_id, u32 config_type, u32 exec0_caps, u32 exec1_caps }
                // config_type: 0..4 or 7 -> 1 executor; 5..6 or 8..9 -> 2 executors (DSDS/DSDA).
                const u32 config_type = slot1_told ? 5u : 0u;
                u32 resp[5] = {
                    1u,                             // count = 1
                    0u,                             // config_id
                    config_type,                    // 5 = dual-SIM (2 executors), 0 = single-SIM (1 executor)
                    0x0000003Fu,                    // executor 0 capabilities
                    slot1_told ? 0x0000003Fu : 0u   // executor 1 capabilities
                };
                PN_INFO("[ril] cmd=6 p0=5 -> config_type=%u (sim1_told=%d)", config_type, slot1_told);
                push_reply(st, 1, req.cmd_id, req.context, resp, sizeof(resp));
            } else {
                u32 err[4] = {16, 0, 0x81000001u, 0};
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
            }
            break;
        }
        case 7: {  // RIL_GetDeviceInfo: Android does not expose IMEI/MEID to this app.
            u32 err[4] = {16, 0, 0x81000001u, 0};
            push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
            break;
        }
        case 8: {  // RIL_GetEquipmentState -> u32 (1-based hypothesis from CellularAPI.dll 0x1800527a0 + live cmd=9 p0=2)
            const bool on = phone().cellular_os_enabled.load(std::memory_order_acquire);
            u32 eq = on ? 2u : 1u;  // 2 = RIL_EQSTATE_FULL, 1 = RIL_EQSTATE_MINIMUM
            push_reply(st, 1, req.cmd_id, req.context, &eq, sizeof(eq));
            break;
        }
        case 9: {  // RIL_SetEquipmentState(dwState = p0)
            const bool on = (p0 == 2u);
            phone().cellular_os_enabled.store(on, std::memory_order_release);
            ++phone().network;
            ++phone().cellular_seq;
            phone().changed.notify_all();
            PN_INFO("[ril] RIL_SetEquipmentState -> %u (cellular_os_enabled=%d)", p0, on);
            push_reply(st, 1, req.cmd_id, req.context);
            break;
        }
        case 12: {  // RIL_EnumerateSlots -> { cbSize, dwParams, dwNumOfUiccSlots, dwSlotState[0..n-1] }
            u32 slots[5]{};
            u32 blen = 0;
            bool sim0 = false, sim1 = false, slot1_present = false;
            fill_slot_info(slots, blen, sim0, sim1, slot1_present);
            {
                std::lock_guard lk(st.mu);
                st.enum_done = true;
            }
            // Verified against CellularAPI.dll (0x18002d170..0x18002d28c & 0x1800690f0..0x180069230):
            // cbSize == (dwNumOfUiccSlots + 3) * 4, dwParams bit 0 set, ACTIVE = 5, EMPTY = 3.
            PN_INFO("[ril] cmd=12 -> sim0=%d sim1=%d slot1_present=%d (ACTIVE=5, EMPTY=3)", sim0, sim1, slot1_present);
            push_reply(st, 1, req.cmd_id, req.context, slots, blen);
            std::lock_guard lk(st.mu);
            if (!st.slot_info_sent) {
                st.slot_info_sent = true;
                std::memcpy(st.last_slots, slots, blen);
                st.last_slots_len = blen;
                st.has_last_slots = true;
                PN_INFO("[ril] push RIL_NOTIFY_SLOTINFOCHANGED (sim0=%d sim1=%d blen=%u)", sim0, sim1, blen);
                push_notify_locked(st, kNotifySlotInfoChanged, slots, blen);
            }
            queue_live_updates_locked(st);
            break;
        }
        case 13: {  // RIL_GetCardInfo(slot) -> RIL_CARDINFO (0x160 B, nt/uicc.hpp)
            // A card Android says is there, with the one USIM application Windows opens the card by. Answering an
            // error for a card that is in the phone is what makes Windows call it missing; the ICCID stays empty
            // because only a privileged program may read it, and the handle is this kernel's token, not the card's.
            if (!slot_has_card(p0)) {
                u32 err[4] = {16, 0, 0x81000001u, 0};
                PN_REFUSED("[ril] cmd=13 slot=%u: no card there", p0);
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
                break;
            }
            const uicc::CardInfo card = uicc::card_info(p0);
            PN_INFO("[ril] cmd=13 slot=%u -> card present, one USIM (handle 0x%x)", p0, card.app.handle);
            push_reply(st, 1, req.cmd_id, req.context, &card, sizeof(card));
            break;
        }
        case 19: {  // RIL_GetIMSI: Android does not expose IMSI to this app.
            u32 err[4] = {16, 0, 0x81000001u, 0};
            push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
            break;
        }
        case 21: {  // RIL_GetUiccLockState(hUiccApp=p0, dwKeyRef=p1) -> RILUICCLOCKSTATE (28 B, rilapitypes.h)
            const int card_slot = uicc::slot_of(p0);
            if (card_slot < 0 || !slot_has_card(static_cast<u32>(card_slot))) {
                u32 err[4] = {16, 0, 0x81000001u, 0};
                PN_REFUSED("[ril] cmd=21 hApp=0x%x: no card by that handle", p0);
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
                break;
            }
            struct {
                u32 cbSize;
                u32 dwParams;
                u32 hUiccApp;
                u32 dwKeyRef;
                u32 dwLockState;
                u32 dwVerifyAttemptsLeft;
                u32 dwUnblockAttemptsLeft;
            } ls = {
                28u,
                0x03u,  // UICCLOCK | LOCKSTATE: the attempts are left out, because Android counts them itself
                p0,
                p1,
                0u,     // RIL_UICCLOCKSTATE_NONE: the PIN, if the card has one, is entered on the phone, not in Windows
                0u,
                0u,
            };
            static_assert(sizeof(ls) == 0x1C);
            PN_INFO("[ril] cmd=21 hApp=0x%x key=%u -> dwLockState=%u", p0, p1, ls.dwLockState);
            push_reply(st, 1, req.cmd_id, req.context, &ls, sizeof(ls));
            break;
        }
        case 27: {  // RIL_GetUiccAppPersoCheckState(hUiccApp=p0) -> RILUICCAPPPERSOCHECKSTATUS (20 B, CellularAPI.dll 0x1800567f4)
            struct {
                u32 cbSize;
                u32 dwParams;
                u32 hUiccApp;
                u32 dwPersoFeature;
                u32 dwPersoCheckState;
            } ps = {
                20u,
                0x07u,  // (dwParams & 5) == 5 checked at CellularAPI.dll 0x180056800
                p0,
                0u,
                2u,     // 1-based test for RIL_PERSOCHECKSTATE_PASS (error fallback at 0x180056838 uses w3=1)
            };
            static_assert(sizeof(ps) == 0x14);
            PN_INFO("[ril] cmd=27 hApp=0x%x -> dwPersoCheckState=%u", p0, ps.dwPersoCheckState);
            push_reply(st, 1, req.cmd_id, req.context, &ps, sizeof(ps));
            break;
        }
        case 35: {  // RIL_GetAllEmergencyNumbers (0x23) -> empty list count=0
            u32 count = 0;
            push_reply(st, 1, req.cmd_id, req.context, &count, sizeof(count));
            break;
        }
        case 37: {  // RIL_GetRadioConfiguration -> u32 config index
            u32 idx = 0;
            push_reply(st, 1, req.cmd_id, req.context, &idx, sizeof(idx));
            break;
        }
        case 44: {  // RIL_GetCurrentRegStatus(dwExecutor = p0) -> RILREGSTATUSINFO (0xEC = 236 B)
            const u32 exec = p0 < kMaxSims ? p0 : 0u;
            CellularState cs{};
            {
                win32k::UserGuard g;
                cs = phone().cellular[exec];
            }
            const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
            RilRegStatusInfo reg{};
            build_reg_status(exec, cs, radio_on, reg);
            PN_INFO("[ril] cmd=44 exec=%u -> status=%u sys=0x%x params=0x%x on_params=0x%x",
                    exec, reg.dwRegStatus, reg.ratAccessTechnology.dwSystemType,
                    reg.dwParams, reg.ronCurrentOperator.dwParams);
            push_reply(st, 1, req.cmd_id, req.context, &reg, sizeof(reg));
            {
                std::lock_guard lk(st.mu);
                st.last_reg[exec] = reg;
                st.has_last_reg[exec] = true;
            }
            break;
        }
        case 45: {  // RIL_GetSignalQuality(dwExecutor = p0) -> RILSIGNALQUALITY (0x1C = 28 B)
            const u32 exec = p0 < kMaxSims ? p0 : 0u;
            CellularState cs{};
            {
                win32k::UserGuard g;
                cs = phone().cellular[exec];
            }
            const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
            RilSignalQuality sq{};
            build_signal_quality(exec, cs, radio_on, sq);
            PN_INFO("[ril] cmd=45 exec=%u -> bars=%d sys=0x%x radio_on=%d",
                    exec, sq.nNumSignalBars, sq.dwSystemType, radio_on);
            push_reply(st, 1, req.cmd_id, req.context, &sq, sizeof(sq));
            {
                std::lock_guard lk(st.mu);
                st.last_sq[exec] = sq;
                st.has_last_sq[exec] = true;
            }
            break;
        }
        case 49: {  // RIL_Dial(dwExecutor = p0, RILADDRESS at +4): Android Telecom places the call
            const u32 exec = p0 < kMaxSims ? p0 : 0u;
            if (plen < 4 + sizeof(RilAddress)) {
                u32 err[4] = {16, 0, 0x81000001u, 0};
                PN_REFUSED("[ril] cmd=49: request too short (plen=%u)", plen);
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
                break;
            }
            RilAddress addr{};
            std::memcpy(&addr, gp<u8>(buf) + sizeof(RilReqHeader) + 4, sizeof(addr));
            addr.cbSize = sizeof(addr);
            addr.wszAddress[std::size(addr.wszAddress) - 1] = 0;
            const std::string number = dial_digits(addr);
            if (number.empty()) {
                u32 err[4] = {16, 0, 0x81000001u, 0};
                PN_REFUSED("[ril] cmd=49 slot=%u: no number to dial", exec);
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
                break;
            }
            u32 token = 0;
            {
                std::lock_guard lk(st.mu);
                token = ++g_next_token;
                st.pending[token] = PendingHost{call_lines::Action::kDial, req.cmd_id, req.context, exec, addr};
            }
            PN_INFO("[ril] cmd=49 slot=%u token=%u digits=%u -> Android Telecom", exec, token,
                    static_cast<u32>(number.size()));
            // The reply waits for Android: the call exists only once Telecom took it.
            win32k::tell_display(call_lines::request_line(call_lines::Action::kDial, exec, token, number));
            break;
        }
        case 50: {  // RIL_ManageCalls(dwExecutor = p0, dwCommand = p1, dwID = p2)
            // Live on a phone, End call arrives as dwCommand 3 and Hold as 4 (the branch's note).
            const u32 exec = p0 < kMaxSims ? p0 : 0u;
            const call_lines::Action kind = call_lines::manage_action(p1);
            if (kind == call_lines::Action::kUnsupported) {
                // Hold and the rest have no counterpart Android lets an app call: refuse rather than pretend.
                u32 err[4] = {16, 0, 0x81000001u, 0};
                PN_REFUSED("[ril] cmd=50: command %u has no Android counterpart", p1);
                push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
                break;
            }
            u32 token = 0;
            {
                std::lock_guard lk(st.mu);
                token = ++g_next_token;
                st.pending[token] = PendingHost{kind, req.cmd_id, req.context, exec, {}};
            }
            PN_INFO("[ril] cmd=50 slot=%u command=%u token=%u -> Android Telecom", exec, p1, token);
            win32k::tell_display(call_lines::request_line(kind, exec, token));
            break;
        }
        // SMS has no Android host transport yet: no message is sent, no inbox is invented.
        case 67:  // RIL_SendDTMF
        case 68:  // RIL_StartDTMF
        case 69:  // RIL_StopDTMF
        case 70:  // RIL_GetMsgServiceOptions
        case 76:  // RIL_GetMsgInUiccStatus
        case 78:  // RIL_SetMsgMemoryStatus
        case 79:  // RIL_SendMsg
        case 80:  // RIL_GetSMSC
        case 81:  // RIL_SetSMSC
        case 82: { // RIL_GetIMSStatus
            u32 err[4] = {16, 0, 0x81000001u, 0};
            PN_REFUSED("[ril] unsupported call/SMS command cmd=%u", req.cmd_id);
            push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
            break;
        }
        case 91: {  // RIL_GetRFState (0x5b) -> match cellular_os_enabled
            u32 rf = phone().cellular_os_enabled.load(std::memory_order_acquire) ? 1u : 0u;
            push_reply(st, 1, req.cmd_id, req.context, &rf, sizeof(rf));
            break;
        }
        case 113: { // RIL_GetEmergencyMode (0x71) -> u32 mode (0 = not in emergency mode)
            u32 mode = 0;
            push_reply(st, 1, req.cmd_id, req.context, &mode, sizeof(mode));
            break;
        }
        case 114: { // RIL_GetExecutorRFState (0x72)
            u32 rf = phone().cellular_os_enabled.load(std::memory_order_acquire) ? 1u : 0u;
            push_reply(st, 1, req.cmd_id, req.context, &rf, sizeof(rf));
            break;
        }
        case 115: { // RIL_SetExecutorRFState (0x73)
            const bool on = p1 != 0;
            phone().cellular_os_enabled.store(on, std::memory_order_release);
            ++phone().network;
            ++phone().cellular_seq;
            phone().changed.notify_all();
            PN_INFO("[ril] RIL_SetExecutorRFState -> %d", on);
            push_reply(st, 1, req.cmd_id, req.context);
            break;
        }
        default: {
            u32 err[4] = {16, 0, 0x81000001u, 0};
            push_reply(st, 2, req.cmd_id, req.context, err, sizeof(err));
            break;
        }
    }
    retry_io();
    complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, len);
    return st::SUCCESS;
}

// Android's answer to a dial, an answer or a hang-up: the request that was waiting for it is answered now.
void ril_host_call_result(size_t slot, u32 token, bool ok) {
    for (auto& st : open_states()) {
        PendingHost ph{};
        u32 id = 0;
        {
            std::lock_guard lk(st->mu);
            auto it = st->pending.find(token);
            if (it == st->pending.end()) continue;
            ph = it->second;
            st->pending.erase(it);
            if (ok && ph.kind == call_lines::Action::kDial) {
                id = ++st->call_seq;
                if (id == 0 || id == 0xFFFFFFFFu) id = ++st->call_seq;
                st->call_id = id;
                st->call_active = true;
                st->call_exec = ph.exec;
                st->call_status = 2u;  // RIL_CPISTAT_NEW_OUTGOING
                st->call_direction = 2u;
                st->call_addr = ph.addr;
            }
        }
        if (!ok) {
            u32 err[4] = {16, 0, 0x81000001u, 0};
            PN_REFUSED("[ril] Android refused to %s on slot %u", call_lines::action_name(ph.kind), ph.exec);
            push_reply(*st, 2, ph.cmd_id, ph.ctx, err, sizeof(err));
        } else if (ph.kind == call_lines::Action::kDial) {
            push_reply(*st, 1, ph.cmd_id, ph.ctx, &id, sizeof(id));
            RilCallInfoV2 ci{};
            build_call_info(ph.exec, id, 2u, 2u, ph.addr, ci);
            {
                std::lock_guard lk(st->mu);
                push_notify_locked(*st, kNotifyCallProgressInfo, &ci, sizeof(ci));
            }
            PN_INFO("[ril] Android took the call: slot=%u call=%u", ph.exec, id);
        } else {
            push_reply(*st, 1, ph.cmd_id, ph.ctx);
            PN_INFO("[ril] Android did %s on slot=%u", call_lines::action_name(ph.kind), ph.exec);
        }
    }
    (void)slot;
    retry_io();
}

// What Android's Telecom says a call is doing: 3 ringing, 4 off the hook, 5 no call any more.
void ril_host_call_state(size_t slot, u32 status) {
    if (status < 3u || status > 5u) return;
    for (auto& st : open_states()) {
        u32 id = 0, exec = 0;
        RilAddress addr{};
        u32 direction = 0;
        {
            std::lock_guard lk(st->mu);
            if (status == 3u && !st->call_active) {
                id = ++st->call_seq;
                if (id == 0 || id == 0xFFFFFFFFu) id = ++st->call_seq;
                st->call_id = id;
                st->call_active = true;
                st->call_exec = slot < kMaxSims ? static_cast<u32>(slot) : 0u;
                st->call_status = 3u;
                st->call_direction = 1u;
                st->call_addr = {};
                st->call_addr.cbSize = sizeof(st->call_addr);
                st->call_addr.dwParams = 0x07u;
            }
            if (!st->call_active) continue;
            st->call_status = status;
            if (status == 5u) st->call_active = false;
            id = st->call_id;
            exec = st->call_exec;
            addr = st->call_addr;
            direction = st->call_direction;
        }
        RilCallInfoV2 ci{};
        build_call_info(exec, id, direction, status, addr, ci);
        {
            std::lock_guard lk(st->mu);
            push_notify_locked(*st, kNotifyCallProgressInfo, &ci, sizeof(ci));
        }
        PN_INFO("[ril] Android call state: slot=%u call=%u status=%u", exec, id, status);
    }
    retry_io();
}

}  // namespace pn
