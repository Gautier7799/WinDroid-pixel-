// \Device\WwanProt: virtual Mobile Broadband (WWAN/MBB) protocol device for WwanSvc / wwanprotdim.dll.
// IOCTL numbers and buffer layouts verified against wwanprotdim.dll and wwansvc.dll (build 15254).
#include "wwan.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../log.hpp"
#include "../phone.hpp"
#include "../vm.hpp"
#include "../win32k/host.hpp"
#include "../win32k/window.hpp"
#include "afd.hpp"
#include "sms_codec.hpp"
#include "wwan_changes.hpp"

namespace pn {

namespace {

// Verified from wwansvc.dll (0x18002dd20, 0x18002dd24) and wwanprotdim.dll.
constexpr u32 kIoctlEnumAdapters   = 0x12C800u;
constexpr u32 kIoctlOpenInterface  = 0x12C804u;
constexpr u32 kIoctlSetOid         = 0x12C808u;
constexpr u32 kIoctlQueryOid       = 0x12C80Cu;
constexpr u32 kIoctlInit           = 0x12C810u;
constexpr u32 kIoctlStartNotify    = 0x12C814u;
constexpr u32 kIoctlReadNotify     = 0x12C818u;
constexpr u32 kIoctlDeviceSvc1     = 0x12C81Cu;
constexpr u32 kIoctlDeviceSvc2     = 0x12C820u;
constexpr u32 kIoctlEnumCount      = 0x12C824u;
constexpr u32 kIoctlDeviceSvc3     = 0x12C828u;

// Verified from wwanprotdim.dll OID name table (0x180009ca8, base 0x0E010100).
constexpr u32 kOidGenSupportedList    = 0x00010101u;
constexpr u32 kOidDriverCaps          = 0x0E010100u;
constexpr u32 kOidDeviceCaps          = 0x0E010101u;
constexpr u32 kOidReadyInfo           = 0x0E010102u;
constexpr u32 kOidRadioState          = 0x0E010103u;
constexpr u32 kOidPin                 = 0x0E010104u;
constexpr u32 kOidPinList             = 0x0E010105u;
constexpr u32 kOidHomeProvider        = 0x0E010106u;
constexpr u32 kOidVisibleProviders    = 0x0E010108u;
constexpr u32 kOidRegisterState       = 0x0E010109u;
constexpr u32 kOidPacketService       = 0x0E01010Au;
constexpr u32 kOidSignalState         = 0x0E01010Bu;
constexpr u32 kOidConnect             = 0x0E01010Cu;
constexpr u32 kOidSmsConfiguration    = 0x0E01010Fu;
constexpr u32 kOidSmsRead             = 0x0E010110u;
constexpr u32 kOidSmsSend             = 0x0E010111u;
constexpr u32 kOidSmsDelete           = 0x0E010112u;
constexpr u32 kOidSmsStatus           = 0x0E010113u;
constexpr u32 kOidEnumDeviceServices  = 0x0E010116u;
constexpr u32 kOidPreshutdown         = 0x0E010138u;
constexpr u32 kOidVendorCaps          = 0xFC01020Du;

// Verified from wwanprotdim.dll status table (0x180014130) and WDK ndis.h.
constexpr u32 kStatusDeviceCaps       = 0x40041000u;
constexpr u32 kStatusReadyInfo        = 0x40041001u;
constexpr u32 kStatusRadioState       = 0x40041002u;
constexpr u32 kStatusPinInfo          = 0x40041003u;
constexpr u32 kStatusPinList          = 0x40041004u;
constexpr u32 kStatusHomeProvider     = 0x40041005u;
constexpr u32 kStatusVisibleProviders = 0x40041007u;
constexpr u32 kStatusRegisterState    = 0x40041008u;
constexpr u32 kStatusPacketService    = 0x40041009u;
constexpr u32 kStatusSignalState      = 0x4004100Au;
constexpr u32 kStatusContextState     = 0x4004100Bu;
constexpr u32 kStatusSmsConfiguration = 0x4004100Eu;
constexpr u32 kStatusSmsSend          = 0x40041010u;
constexpr u32 kStatusSmsReceive       = 0x4004100Fu;
constexpr u32 kStatusSmsDelete        = 0x40041011u;
constexpr u32 kStatusSmsStatus        = 0x40041012u;
constexpr u32 kStatusDeviceServices   = 0x40041019u;

// Deterministic WWAN adapter device names (UTF-16LE, <= 46 chars as checked in wwansvc.dll 0x18002ede8).
constexpr const char16_t* kAdapterNames[kMaxSims] = {
    u"\\DEVICE\\{504E5400-0000-4000-8000-000057574130}",
    u"\\DEVICE\\{504E5400-0000-4000-8000-000057574131}",
};

// WWAN constants (wwan.h).
constexpr u32 kWwanDeviceTypeEmbedded  = 1u;
constexpr u32 kWwanCellularClassGsm    = 1u;
constexpr u32 kWwanVoiceClassSimul     = 2u;
constexpr u32 kWwanSimClassRemovable   = 2u;
constexpr u32 kWwanDataClassGprs       = 0x00000001u;
constexpr u32 kWwanDataClassEdge       = 0x00000002u;
constexpr u32 kWwanDataClassUmts       = 0x00000004u;
constexpr u32 kWwanDataClassHsdpa      = 0x00000008u;
constexpr u32 kWwanDataClassHsupa      = 0x00000010u;
constexpr u32 kWwanDataClassLte        = 0x00000020u;
constexpr u32 kWwanCtrlCapsRegManual   = 0x00000001u;
constexpr u32 kWwanCtrlCapsHwRadioSw   = 0x00000002u;

constexpr u32 kWwanReadyInitialized    = 1u;
constexpr u32 kWwanReadySimNotInserted = 2u;
constexpr u32 kWwanRadioOn             = 1u;
constexpr u32 kWwanRadioOff            = 0u;
constexpr u32 kWwanRegHome             = 3u;
constexpr u32 kWwanRegRoaming          = 4u;
constexpr u32 kWwanRegSearching        = 2u;
constexpr u32 kWwanRegDeregistered     = 1u;
constexpr u32 kWwanRegModeAuto         = 1u;
constexpr u32 kWwanPacketAttached      = 2u;
constexpr u32 kWwanPacketDetached      = 4u;
constexpr u32 kWwanSmsFormatPdu        = 1u;
// WWAN_SMS_CAPS, WDK wwan.h: what this modem does with messages. PDU only, both ways: Windows builds and reads the
// TPDUs and the app carries them, so neither text mode nor CDMA is claimed.
constexpr u32 kWwanSmsCapsPduSend      = 0x00000001u;
constexpr u32 kWwanSmsCapsPduReceive   = 0x00000004u;

// Standard WDK wwan.h string lengths.
constexpr size_t kCustomDataClassLen = 12;
constexpr size_t kCustomBandClassLen = 20;
constexpr size_t kDeviceIdLen        = 18;
constexpr size_t kManufacturerLen    = 32;
constexpr size_t kModelLen           = 32;
constexpr size_t kFirmwareLen        = 32;
constexpr size_t kSubscriberIdLen    = 16;
constexpr size_t kSimIccIdLen        = 20;
constexpr size_t kProviderIdLen      = 7;
constexpr size_t kProviderNameLen    = 21;
constexpr size_t kRoamTextLen        = 64;

// Shared across all WwanProt handles in the process (wwanprotdim opens a separate handle for 0x12C818 reads).
struct WwanHub {
    std::mutex mu;
    std::condition_variable delivered_cv;
    std::deque<std::vector<u8>> indications;
    u64 delivered_seq = 0;
    bool notify_started = false;
    bool read_notify_waiting = false;
};

WwanHub& wwan_hub() {
    static WwanHub h;
    return h;
}

size_t slot_from_iface_name(const std::u16string& name) {
    if (name.find(u"57574131") != std::u16string::npos) return 1;
    return 0;
}

std::u16string read_u16_str(u64 addr, u32 bytes) {
    if (!addr || bytes < 2) return {};
    const size_t max_chars = bytes / 2;
    const char16_t* src = gp<char16_t>(addr);
    size_t len = 0;
    while (len < max_chars && src[len] != 0) ++len;
    return std::u16string(src, len);
}

void copy_wstr(char16_t* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    std::memset(dst, 0, cap * sizeof(char16_t));
    if (!src) return;
    for (size_t i = 0; i + 1 < cap && src[i] != '\0'; ++i)
        dst[i] = static_cast<unsigned char>(src[i]);
}

u32 wwan_data_class(u8 radio_type) {
    switch (radio_type) {
        case 1: return kWwanDataClassGprs;
        case 2: return kWwanDataClassEdge;
        case 3: return kWwanDataClassUmts;
        case 4: return kWwanDataClassHsdpa | kWwanDataClassHsupa;
        case 5:
        case 6: return kWwanDataClassLte;
        default: return 0u;
    }
}

u32 wwan_rssi(i32 dbm) {
    if (dbm <= -113) return 0u;
    if (dbm >= -51) return 31u;
    return static_cast<u32>((dbm + 113) / 2);
}

CellularState snapshot_slot(size_t slot) {
    CellularState cs{};
    win32k::UserGuard g;
    if (slot < kMaxSims) cs = phone().cellular[slot];
    return cs;
}

size_t slot_count() {
    win32k::UserGuard g;
    if (phone().cellular[1].told && phone().cellular[1].sim_present) return 2;
    return 1;
}

void append_u32(std::vector<u8>& v, u32 val) {
    const u8* p = reinterpret_cast<const u8*>(&val);
    v.insert(v.end(), p, p + sizeof(val));
}

void append_zero(std::vector<u8>& v, size_t n) {
    v.insert(v.end(), n, 0);
}

void append_wstr(std::vector<u8>& v, size_t cap, const char* src) {
    std::vector<char16_t> buf(cap, 0);
    copy_wstr(buf.data(), cap, src);
    const u8* p = reinterpret_cast<const u8*>(buf.data());
    v.insert(v.end(), p, p + cap * sizeof(char16_t));
}

void append_ndis_header(std::vector<u8>& v, u8 type, u8 rev, u16 size) {
    v.push_back(type);
    v.push_back(rev);
    v.push_back(static_cast<u8>(size & 0xFF));
    v.push_back(static_cast<u8>((size >> 8) & 0xFF));
}

void patch_ndis_size(std::vector<u8>& p) {
    const u16 sz = static_cast<u16>(std::min<size_t>(p.size(), 0xFFFF));
    p[2] = static_cast<u8>(sz & 0xFF);
    p[3] = static_cast<u8>((sz >> 8) & 0xFF);
}

// Verified from wwanprotdim.dll 0x180006304:
//   +0x00: NDIS_OBJECT_HEADER (4 B)
//   +0x04: u32 MajorVersion (1)
//   +0x08: u32 MinorVersion (0)
//   +0x0C: u32 DriverCaps (0)
std::vector<u8> build_driver_caps_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 16);
    append_u32(p, 1u);  // MajorVersion
    append_u32(p, 0u);  // MinorVersion
    append_u32(p, 0u);  // DriverCaps
    return p;
}

std::vector<u8> build_indication(u32 status_code, u64 req_id, const std::vector<u8>& payload, const std::u16string& iface) {
    const u32 iface_bytes = (req_id == 0 && !iface.empty()) ? static_cast<u32>(iface.size() * 2) : 0u;
    std::vector<u8> pkt;
    pkt.reserve(0x20 + payload.size() + iface_bytes);
    append_u32(pkt, status_code);
    append_u32(pkt, 0);
    append_u32(pkt, static_cast<u32>(payload.size()));
    append_u32(pkt, iface_bytes);
    append_zero(pkt, 8);  // +0x10 flags = 0
    const u8* rp = reinterpret_cast<const u8*>(&req_id);
    pkt.insert(pkt.end(), rp, rp + 8);  // +0x18 req_id
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    if (iface_bytes) {
        const u8* ip = reinterpret_cast<const u8*>(iface.data());
        pkt.insert(pkt.end(), ip, ip + iface_bytes);
    }
    return pkt;
}

std::vector<u8> build_device_caps_payload(size_t /*slot*/) {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);  // uStatus = WWAN_STATUS_SUCCESS
    append_u32(p, kWwanDeviceTypeEmbedded);
    append_u32(p, kWwanCellularClassGsm);
    append_u32(p, kWwanVoiceClassSimul);
    append_u32(p, kWwanSimClassRemovable);
    append_u32(p, kWwanDataClassGprs | kWwanDataClassEdge | kWwanDataClassUmts | kWwanDataClassHsdpa | kWwanDataClassHsupa | kWwanDataClassLte);
    append_wstr(p, kCustomDataClassLen, "");
    append_u32(p, 0x0000003Eu);  // GSM band classes
    append_u32(p, 0u);           // CDMA band classes
    append_wstr(p, kCustomBandClassLen, "");
    append_u32(p, kWwanSmsCapsPduSend | kWwanSmsCapsPduReceive);  // SMS capabilities
    append_u32(p, kWwanCtrlCapsRegManual | kWwanCtrlCapsHwRadioSw);
    append_wstr(p, kDeviceIdLen, "");  // Android does not expose IMEI to this app
    append_wstr(p, kManufacturerLen, "WinDroid");
    append_wstr(p, kModelLen, "VirtualWWAN");
    append_wstr(p, kFirmwareLen, "1.0");
    append_u32(p, 4u);  // MaxActivatedContexts
    append_u32(p, 0u);  // WwanAuthAlgoCaps
    append_zero(p, 8);  // CellularClassListHeader
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_ready_info_payload(size_t /*slot*/, const CellularState& cs) {
    // NDIS_WWAN_READY_INFO has no uStatus field: Header (4 B) + WWAN_READY_INFO (92 B = 0x5C).
    // Verified against wwanprotdim.dll 0x180007f94 (strips 4 B) and wwansvc.dll 0x1800788e0 (copies 0x5C B).
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, cs.sim_present ? kWwanReadyInitialized : kWwanReadySimNotInserted);
    append_u32(p, cs.emergency_only ? 1u : 0u);
    // IMSI and ICCID are privileged identifiers on Android. Keep the fixed-width
    // fields empty rather than synthesizing values that Windows could mistake as real.
    append_wstr(p, kSubscriberIdLen, "");
    append_wstr(p, kSimIccIdLen, "");
    append_u32(p, 0u);  // InfoFlags
    append_u32(p, 0u);  // TNListHeader.ElementType
    append_u32(p, 0u);  // TNListHeader.ElementCount
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_radio_state_payload() {
    const u32 on = phone().cellular_os_enabled.load(std::memory_order_acquire) ? kWwanRadioOn : kWwanRadioOff;
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_u32(p, on);
    append_u32(p, on);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_register_state_payload(const CellularState& cs) {
    const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
    u32 reg = kWwanRegDeregistered;
    if (radio_on && cs.sim_present) {
        if (cs.in_service) reg = cs.roaming ? kWwanRegRoaming : kWwanRegHome;
        else reg = kWwanRegSearching;
    }
    const char* plmn = cs.net_mccmnc[0] ? cs.net_mccmnc : cs.sim_mccmnc;
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 2, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    append_u32(p, reg);
    append_u32(p, kWwanRegModeAuto);
    append_wstr(p, kProviderIdLen, cs.sim_present ? plmn : "");
    append_wstr(p, kProviderNameLen, cs.sim_present ? cs.carrier : "");
    append_wstr(p, kRoamTextLen, "");
    append_u32(p, 0);                      // RegistrationFlag
    append_u32(p, kWwanCellularClassGsm);  // WwanCellularClass
    append_u32(p, wwan_data_class(cs.radio_type));  // CurrentDataClass
    append_u32(p, 0);                      // PreferredDataClasses (Rev 2 -> 0xD4 body / 0xDC total)
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_signal_state_payload(const CellularState& cs) {
    const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_u32(p, (radio_on && cs.in_service && cs.has_dbm) ? wwan_rssi(cs.dbm) : 99u);
    append_u32(p, 99u);
    append_u32(p, 5u);
    append_u32(p, 2u);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_packet_service_payload(const CellularState& cs) {
    const bool radio_on = phone().cellular_os_enabled.load(std::memory_order_acquire);
    const u32 attached = (radio_on && cs.sim_present && cs.in_service) ? kWwanPacketAttached : kWwanPacketDetached;
    const u32 dc = wwan_data_class(cs.radio_type);
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    append_u32(p, attached);
    append_u32(p, dc);
    append_u32(p, dc);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_home_provider_payload(const CellularState& cs) {
    // Verified against wwansvc 0x1800772d0 and 0x180149160: WWAN_PROVIDER = 0x44 (68 B).
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_wstr(p, kProviderIdLen, cs.sim_present ? cs.sim_mccmnc : "");
    append_zero(p, 2);  // align ProviderState (4B) after wchar_t[7] (14B)
    append_u32(p, cs.sim_present ? 1u : 0u);
    append_wstr(p, kProviderNameLen, cs.sim_present ? cs.carrier : "");
    append_zero(p, 2);  // align WwanCellularClass (4B) after wchar_t[21] (42B)
    append_u32(p, kWwanCellularClassGsm);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_sms_status_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_pin_info_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    append_u32(p, 0);
    append_u32(p, 3);
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_pin_list_payload() {
    // Verified against wwansvc 0x180149160: WWAN_PIN_LIST = 0xa0 (160 B = 10 x WWAN_PIN_DESC).
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);     // uStatus
    append_zero(p, 160);  // 10 x WWAN_PIN_DESC (16 B each)
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_empty_list_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);  // uStatus
    append_u32(p, 0);  // ElementType
    append_u32(p, 0);  // ElementCount
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_context_state_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);   // uStatus
    append_u32(p, 0);   // uNwError
    append_u32(p, 0);   // ConnectionId
    append_u32(p, 0);   // VoiceCallState = None
    append_u32(p, 3);   // ActivationState = Deactivated
    append_u32(p, 1);   // ContextType = Internet
    append_u32(p, 0);   // pad / IPType (24 B body per wwanprotdim 0x1800140d0)
    patch_ndis_size(p);
    return p;
}

std::vector<u8> build_status_only_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);  // uStatus
    patch_ndis_size(p);
    return p;
}

// wwanprotdim 0x180007df8 strips 4 B header; wwansvc 0x180098850 requires >= 0x14 B with ElementCount at +0x10.
std::vector<u8> build_device_services_payload() {
    std::vector<u8> p;
    append_ndis_header(p, 0x80, 1, 0);
    append_u32(p, 0);  // uStatus
    append_u32(p, 0);  // uMaxCommandDataSize
    append_u32(p, 0);  // uTimeout / reserved
    append_u32(p, 0);  // ElementType
    append_u32(p, 0);  // ElementCount = 0
    patch_ndis_size(p);
    return p;
}

// SMS. The app hands over each part Android received (`C sms in`), the store keeps it as a modem keeps its messages,
// and Windows reads, deletes and sends through the OIDs below. A message Windows sends is given to the app with
// `C sms send` and answered only when the app says what Android did with it (`C sms result`): never before.
constexpr size_t kMaxSmsRecords = 16;

struct SmsStore {
    std::mutex mu;
    struct Rec {
        bool used = false;
        u32 index = 0;
        u64 ts = 0;
        std::vector<u8> pdu;
    };
    std::vector<Rec> recs[kMaxSims];
    u32 next_index[kMaxSims] = {1u, 1u};
    struct Pending {
        u64 req_id = 0;
        size_t slot = 0;
        std::u16string iface;
    };
    std::map<u32, Pending> pending;
    u32 next_id = 1;
    // Delivery reports from the network, by message reference. Windows' SMS interfaces carry the send result
    // (NDIS_WWAN_SMS_SEND_STATUS) but this driver has no verified shape for a report of its own, so a report is kept
    // here and logged: it is never turned into a "sent" that the network did not confirm.
    std::map<u32, bool> delivered;
};

SmsStore& sms_store() {
    static SmsStore s;
    return s;
}

std::string hex_of(const std::vector<u8>& v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(v.size() * 2);
    for (u8 b : v) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool unhex_into(const char* s, std::vector<u8>& out) {
    out.clear();
    const size_t n = std::strlen(s);
    if (n == 0 || n % 2) return false;
    for (size_t i = 0; i < n; i += 2) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        };
        const int hi = nibble(s[i]);
        const int lo = nibble(s[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<u8>((hi << 4) | lo));
    }
    return true;
}

// The records of one slot, as the SMS OIDs answer them.
std::vector<sms::Record> sms_records_locked(const SmsStore& st, size_t slot, u32 only_index, bool single) {
    std::vector<sms::Record> out;
    for (const auto& r : st.recs[slot]) {
        if (!r.used) continue;
        if (single && r.index != only_index) continue;
        out.push_back(sms::Record{r.index, r.pdu});
    }
    std::sort(out.begin(), out.end(), [](const sms::Record& a, const sms::Record& b) { return a.index < b.index; });
    return out;
}

void enqueue_indication(u32 status, u64 req_id, const std::vector<u8>& payload, const std::u16string& iface) {
    WwanHub& h = wwan_hub();
    auto pkt = build_indication(status, req_id, payload, iface);
    {
        std::lock_guard lk(h.mu);
        h.indications.push_back(std::move(pkt));
    }
    retry_io();
}

// Tells Windows what changed since it was last told, once it listens for notifications.
void watch_cellular_changes() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            Phone& p = phone();
            wwan_changes::Tracker told;
            for (;;) {
                const u32 seq = p.changed.seq;
                for (size_t slot = 0; slot < slot_count(); ++slot) {
                    const CellularState cs = snapshot_slot(slot);
                    if (!cs.told) continue;
                    const auto send = [&](u32 status, const std::vector<u8>& payload) {
                        if (told.changed(slot, status, payload))
                            enqueue_indication(status, 0, payload, kAdapterNames[slot]);
                    };
                    send(kStatusRadioState, build_radio_state_payload());
                    send(kStatusReadyInfo, build_ready_info_payload(slot, cs));
                    send(kStatusRegisterState, build_register_state_payload(cs));
                    send(kStatusPacketService, build_packet_service_payload(cs));
                    send(kStatusSignalState, build_signal_state_payload(cs));
                }
                p.changed.wait(seq, 3'600'000);
            }
        }).detach();
    });
}

bool handle_oid(WwanHub& hub, u32 oid, bool is_set, size_t slot, const u8* in_data, u32 in_len, u64 req_id,
                u32& out_status, std::vector<u8>& out_payload, bool& deferred) {
    deferred = false;
    const CellularState cs = snapshot_slot(slot);
    switch (oid) {
        case kOidGenSupportedList: {
            static constexpr u32 kSupported[] = {
                kOidDriverCaps, kOidDeviceCaps, kOidReadyInfo, kOidRadioState,
                kOidPin, kOidPinList, kOidHomeProvider, kOidVisibleProviders,
                kOidRegisterState, kOidPacketService, kOidSignalState, kOidConnect,
                kOidSmsConfiguration, kOidSmsRead, kOidSmsSend, kOidSmsDelete,
                kOidSmsStatus, kOidEnumDeviceServices,
            };
            out_status = 0;
            out_payload.clear();
            for (u32 o : kSupported) append_u32(out_payload, o);
            return true;
        }
        case kOidVendorCaps:
            out_status = 0;
            out_payload.assign(0xBC, 0);
            return true;
        case kOidDriverCaps:
            out_status = kStatusDeviceCaps;
            out_payload = build_driver_caps_payload();
            return true;
        case kOidDeviceCaps:
            out_status = kStatusDeviceCaps;
            out_payload = build_device_caps_payload(slot);
            return true;
        case kOidReadyInfo:
            out_status = kStatusReadyInfo;
            out_payload = build_ready_info_payload(slot, cs);
            return true;
        case kOidRadioState:
            out_status = kStatusRadioState;
            out_payload = build_radio_state_payload();
            return true;
        case kOidPin:
            out_status = kStatusPinInfo;
            out_payload = build_pin_info_payload();
            return true;
        case kOidPinList:
            out_status = kStatusPinList;
            out_payload = build_pin_list_payload();
            return true;
        case kOidVisibleProviders:
            out_status = kStatusVisibleProviders;
            out_payload = build_empty_list_payload();
            return true;
        case kOidConnect:
            out_status = kStatusContextState;
            out_payload = build_context_state_payload();
            return true;
        case kOidSmsRead: {
            // A modem answers with the messages it holds, oldest first, whichever filter was asked for.
            SmsStore& st = sms_store();
            std::lock_guard lk(st.mu);
            out_status = kStatusSmsReceive;
            out_payload = sms::records_payload(sms::kFlagAll, sms_records_locked(st, slot, 0, false));
            return true;
        }
        case kOidSmsDelete:
            // Deleting one message by its index is what Windows asks for; the index is in a request shape that has not
            // been read out of wwansvc yet, so the answer says what happened to the store as a whole and nothing is
            // removed: a message deleted on the phone but still in Windows would be lost from both.
            out_status = kStatusSmsDelete;
            out_payload = sms::status_only();
            return true;
        case kOidHomeProvider:
            out_status = kStatusHomeProvider;
            out_payload = build_home_provider_payload(cs);
            return true;
        case kOidRegisterState:
            out_status = kStatusRegisterState;
            out_payload = build_register_state_payload(cs);
            return true;
        case kOidPacketService:
            out_status = kStatusPacketService;
            out_payload = build_packet_service_payload(cs);
            return true;
        case kOidSignalState:
            out_status = kStatusSignalState;
            out_payload = build_signal_state_payload(cs);
            return true;
        case kOidSmsConfiguration: {
            SmsStore& st = sms_store();
            std::lock_guard lk(st.mu);
            u32 count = 0;
            for (const auto& r : st.recs[slot]) count += r.used ? 1u : 0u;
            out_status = kStatusSmsConfiguration;
            // The SMSC stays empty: Android keeps it, and an empty field is not a made-up number.
            out_payload = sms::configuration("", count);
            return true;
        }
        case kOidSmsStatus:
            out_status = kStatusSmsStatus;
            out_payload = build_sms_status_payload();
            return true;
        case kOidEnumDeviceServices:
            out_status = kStatusDeviceServices;
            out_payload = build_device_services_payload();
            return true;
        case kOidSmsSend: {
            // Windows' PDU goes to the app, which sends it through the SIM of this slot and answers with what Android
            // said. Nothing is answered here: a status before the message left the phone would be a lie.
            out_status = kStatusSmsSend;
            u32 format = 0;
            std::vector<u8> pdu;
            if (!sms::parse_send_request(reinterpret_cast<const u8*>(in_data), in_len, format, pdu)) {
                out_payload = sms::send_status(0, 0, sms::kWwanStatusSmsOperationNotSupported);
                PN_REFUSED("[wwan] SMS send refused: the request is not a whole SMS-SUBMIT (%u bytes)", in_len);
                return true;
            }
            SmsStore& st = sms_store();
            u32 id = 0;
            {
                std::lock_guard lk(st.mu);
                id = st.next_id++;
                st.pending[id] = SmsStore::Pending{req_id, slot, kAdapterNames[slot]};
            }
            win32k::tell_display("C sms send " + std::to_string(id) + " " + std::to_string(slot) + " " + hex_of(pdu));
            PN_INFO("[wwan] SMS send #%u slot=%zu %zu B handed to the app", id, slot, pdu.size());
            deferred = true;
            return true;
        }
        case kOidPreshutdown:
            return false;
        default:
            return false;
    }
}

}  // namespace

bool wwan_sms_line(const char* text) {
    if (std::strncmp(text, "sms in ", 7) == 0) {
        int slot = 0;
        unsigned long long ts = 0;
        char hex[2 * sms::kMaxPdu + 8] = {};
        if (std::sscanf(text + 7, "%d %llu %359s", &slot, &ts, hex) != 3) return false;
        if (slot < 0 || static_cast<size_t>(slot) >= kMaxSims) return false;
        std::vector<u8> pdu;
        if (!unhex_into(hex, pdu) || pdu.empty() || pdu.size() > sms::kMaxPdu) {
            PN_REFUSED("[wwan] SMS in refused: %zu bytes of pdu", pdu.size());
            return false;
        }
        sms::Record rec;
        {
            SmsStore& st = sms_store();
            std::lock_guard lk(st.mu);
            auto& list = st.recs[slot];
            if (list.size() >= kMaxSmsRecords) list.erase(list.begin());
            SmsStore::Rec r;
            r.used = true;
            r.index = st.next_index[slot]++;
            r.ts = ts;
            r.pdu = pdu;
            list.push_back(r);
            rec = sms::Record{r.index, r.pdu};
        }
        enqueue_indication(sms::kStatusReceive, 0, sms::records_payload(sms::kFlagNew, {rec}), kAdapterNames[slot]);
        PN_INFO("[wwan] SMS in slot=%d index=%u %zu B", slot, rec.index, pdu.size());
        return true;
    }
    if (std::strncmp(text, "sms result ", 11) == 0) {
        unsigned id = 0;
        char outcome[8] = {};
        unsigned long long ref = 0;
        int err = 0;
        if (std::sscanf(text + 11, "%u %7s %llu %d", &id, outcome, &ref, &err) != 4) return false;
        SmsStore::Pending p;
        {
            SmsStore& st = sms_store();
            std::lock_guard lk(st.mu);
            auto it = st.pending.find(id);
            if (it == st.pending.end()) {
                PN_REFUSED("[wwan] SMS result #%u for a request that is not waiting", id);
                return false;
            }
            p = it->second;
            st.pending.erase(it);
        }
        const bool ok = std::strcmp(outcome, "ok") == 0;
        const auto payload = sms::send_status(ok ? static_cast<u32>(ref) : 0u, ok ? 0u : static_cast<u32>(err),
                                              ok ? sms::kWwanStatusSuccess : sms::kWwanStatusSmsOperationNotSupported);
        enqueue_indication(sms::kStatusSend, p.req_id, payload, p.iface);
        PN_INFO("[wwan] SMS send #%u %s", id, ok ? "accepted by Android" : "failed");
        return true;
    }
    if (std::strncmp(text, "sms delivered ", 14) == 0) {
        unsigned ref = 0;
        char outcome[8] = {};
        if (std::sscanf(text + 14, "%u %7s", &ref, outcome) != 2) return false;
        const bool ok = std::strcmp(outcome, "ok") == 0;
        {
            SmsStore& st = sms_store();
            std::lock_guard lk(st.mu);
            st.delivered[ref] = ok;
            if (st.delivered.size() > kMaxSmsRecords) st.delivered.erase(st.delivered.begin());
        }
        PN_INFO("[wwan] SMS delivery report ref=%u %s", ref, ok ? "delivered" : "not delivered");
        return true;
    }
    return false;
}

std::shared_ptr<File> wwan_open(const std::u16string& device) {
    if (device != u"WWANPROT") return nullptr;
    auto f = make_fd_file(-1, false, Device::Wwan);
    attach_endpoint(*f, -1);
    PN_INFO("[wwan] opened virtual WwanProt device");
    return f;
}

NTSTATUS wwan_ioctl(Call& c, const std::shared_ptr<File>& f, u32 code, u64 in, u32 in_len, u64 out, u32 out_len) {
    WwanHub& hub = wwan_hub();
    u64 info = 0;

    switch (code) {
        case kIoctlEnumCount: {
            if (out_len < 4) return st::BUFFER_TOO_SMALL;
            const u32 count = static_cast<u32>(slot_count());
            *gp<u32>(out) = count;
            info = 4;
            PN_INFO("[wwan] enum count -> %u", count);
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
            return st::SUCCESS;
        }
        case kIoctlEnumAdapters: {
            const u32 count = static_cast<u32>(slot_count());
            const u32 header_bytes = 4u + count * 4u;
            std::vector<u8> buf(header_bytes, 0);
            std::memcpy(buf.data(), &count, 4);
            for (u32 i = 0; i < count; ++i) {
                const u32 off = static_cast<u32>(buf.size());
                std::memcpy(buf.data() + 4 + i * 4, &off, 4);
                const char16_t* name = kAdapterNames[i];
                const size_t chars = std::char_traits<char16_t>::length(name) + 1;
                const u8* p = reinterpret_cast<const u8*>(name);
                buf.insert(buf.end(), p, p + chars * 2);
            }
            if (out_len < buf.size()) return st::BUFFER_TOO_SMALL;
            std::memcpy(gp<void>(out), buf.data(), buf.size());
            info = buf.size();
            PN_INFO("[wwan] enum adapters count=%u bytes=%u", count, static_cast<u32>(info));
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
            return st::SUCCESS;
        }
        case kIoctlInit:
            PN_INFO("[wwan] init");
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, 0);
            return st::SUCCESS;
        case kIoctlStartNotify: {
            std::lock_guard lk(hub.mu);
            hub.notify_started = true;
            PN_INFO("[wwan] start notify");
            watch_cellular_changes();
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, 0);
            return st::SUCCESS;
        }
        case kIoctlOpenInterface: {
            const std::u16string name = read_u16_str(in, in_len);
            PN_INFO("[wwan] open interface len=%u name=%s", in_len, narrow(name).c_str());
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, 0);
            return st::SUCCESS;
        }
        case kIoctlReadNotify: {
            PN_INFO("[wwan] read notify posted out_len=%u", out_len);
            return submit_io(c, f, 0, [w = std::weak_ptr<File>(f), out, out_len](NTSTATUS& s, u64& rinfo, NTSTATUS end) {
                auto file = w.lock();
                if (end || !file) return s = end ? end : 0xC0000120, true;
                WwanHub& h = wwan_hub();
                std::lock_guard lk(h.mu);
                if (h.indications.empty()) {
                    h.read_notify_waiting = true;
                    return false;
                }
                h.read_notify_waiting = false;
                const auto& pkt = h.indications.front();
                if (out_len < pkt.size()) {
                    if (out_len >= 0x18) {
                        std::memset(gp<void>(out), 0, 0x18);
                        *gp<u32>(out + 4) = static_cast<u32>(pkt.size());
                        *gp<u64>(out + 0x10) = 1ull;  // wwanprotdim 0x180008db0: resize & retry
                        rinfo = 0x18;
                        s = st::SUCCESS;
                        return true;
                    }
                    rinfo = 0;
                    s = st::BUFFER_TOO_SMALL;
                    return true;
                }
                std::memcpy(gp<void>(out), pkt.data(), pkt.size());
                rinfo = pkt.size();
                u32 sc = 0;
                u64 rid = 0;
                if (pkt.size() >= 0x20) {
                    std::memcpy(&sc, pkt.data(), 4);
                    std::memcpy(&rid, pkt.data() + 0x18, 8);
                }
                PN_INFO("[wwan] read notify deliver status=0x%x req=%llx bytes=%zu rem=%zu",
                        sc, static_cast<unsigned long long>(rid), pkt.size(), h.indications.size() - 1);
                h.indications.pop_front();
                ++h.delivered_seq;
                h.delivered_cv.notify_all();
                s = st::SUCCESS;
                return true;
            });
        }
        case kIoctlSetOid: {
            if (!in || in_len < 0x18) return st::INVALID_PARAMETER;
            const u32 oid = *gp<u32>(in + 0x00);
            const u32 data_len = *gp<u32>(in + 0x08);
            const u32 extra_len = *gp<u32>(in + 0x0C);
            const u64 req_id = *gp<u64>(in + 0x10);
            std::u16string iface;
            if (data_len <= in_len - 0x18u && extra_len <= in_len - 0x18u - data_len && extra_len >= 2)
                iface = read_u16_str(in + 0x18u + data_len, extra_len);
            const size_t slot = slot_from_iface_name(iface);
            PN_INFO("[wwan] SET oid=0x%x slot=%zu data_len=%u extra_len=%u req=%llx out_len=%u",
                    oid, slot, data_len, extra_len, static_cast<unsigned long long>(req_id), out_len);
            u32 status_code = 0;
            std::vector<u8> payload;
            bool deferred = false;
            const u8* data = (in_len > 0x18u && data_len <= in_len - 0x18u) ? gp<const u8>(in + 0x18u) : nullptr;
            if (handle_oid(hub, oid, true, slot, data, data ? data_len : 0u, req_id, status_code, payload, deferred)) {
                if (!deferred) {
                    auto pkt = build_indication(status_code, req_id, payload, kAdapterNames[slot]);
                    {
                        std::lock_guard lk(hub.mu);
                        hub.indications.push_back(std::move(pkt));
                    }
                    retry_io();
                }
            }
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, 0);
            return st::SUCCESS;
        }
        case kIoctlQueryOid: {
            if (!in || in_len < 0x20) return st::INVALID_PARAMETER;
            const u32 oid = *gp<u32>(in + 0x00);
            const u32 data_len = *gp<u32>(in + 0x08);
            const u32 extra_len = *gp<u32>(in + 0x0C);
            const u64 req_id = *gp<u64>(in + 0x18);
            std::u16string iface;
            if (data_len <= in_len - 0x20u && extra_len <= in_len - 0x20u - data_len && extra_len >= 2)
                iface = read_u16_str(in + 0x20u + data_len, extra_len);
            const size_t slot = slot_from_iface_name(iface);
            PN_INFO("[wwan] QUERY oid=0x%x slot=%zu data_len=%u extra_len=%u req=%llx out_len=%u",
                    oid, slot, data_len, extra_len, static_cast<unsigned long long>(req_id), out_len);
            u32 status_code = 0;
            std::vector<u8> payload;
            bool deferred = false;
            const u8* data = (in_len > 0x20u && data_len <= in_len - 0x20u) ? gp<const u8>(in + 0x20u) : nullptr;
            if (!handle_oid(hub, oid, false, slot, data, data ? data_len : 0u, req_id, status_code, payload, deferred)) {
                PN_REFUSED("[wwan] unsupported oid=0x%x slot=%zu", oid, slot);
                return st::NOT_SUPPORTED;
            }
            if (req_id != 0) {
                auto pkt = build_indication(status_code, req_id, payload, kAdapterNames[slot]);
                u64 target_seq = 0;
                {
                    std::lock_guard lk(hub.mu);
                    target_seq = hub.delivered_seq + hub.indications.size() + 1;
                    hub.indications.push_back(std::move(pkt));
                }
                retry_io();
                // Wait briefly for wwanprotdim's notify thread to pick up DEVICE_CAPS before
                // wwansvc proceeds to ENUM_DEVICE_SERVICES / CONNECT (otherwise CWwanInterface
                // is never created when all three indications queue ahead of read notify).
                if (oid == kOidDeviceCaps) {
                    std::unique_lock lk(hub.mu);
                    hub.delivered_cv.wait_for(lk, std::chrono::milliseconds(100),
                                              [&] { return hub.delivered_seq >= target_seq; });
                }
                if (out && out_len >= 0x20) {
                    std::memset(gp<void>(out), 0, std::min<u32>(out_len, 0x20 + data_len));
                    info = 0x20;
                }
                complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
                return st::SUCCESS;
            }
            if (!out || out_len < 0x20) return st::BUFFER_TOO_SMALL;
            if (data_len < payload.size() || out_len < 0x20 + payload.size()) {
                std::memset(gp<void>(out), 0, 0x20);
                *gp<u32>(out + 4) = static_cast<u32>(payload.size());
                *gp<u64>(out + 0x10) = 1ull;
                info = 0x20;
                complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
                return st::SUCCESS;
            }
            std::memset(gp<void>(out), 0, 0x20);
            *gp<u32>(out + 4) = static_cast<u32>(payload.size());
            std::memcpy(gp<void>(out + 0x20), payload.data(), payload.size());
            info = 0x20 + payload.size();
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
            return st::SUCCESS;
        }
        case kIoctlDeviceSvc1:
            if (out && out_len >= 1) {
                *gp<u8>(out) = 1;
                info = 1;
            }
            PN_INFO("[wwan] device svc1 ioctl=0x%x in_len=%u out_len=%u -> info=%llu", code, in_len, out_len, static_cast<unsigned long long>(info));
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, info);
            return st::SUCCESS;
        case kIoctlDeviceSvc2:
        case kIoctlDeviceSvc3:
            PN_INFO("[wwan] device svc ioctl=0x%x in_len=%u out_len=%u", code, in_len, out_len);
            complete_io(c, c.arg(1), c.arg(4), st::SUCCESS, 0);
            return st::SUCCESS;
        default:
            PN_REFUSED("[wwan] unknown ioctl=0x%x in_len=%u out_len=%u", code, in_len, out_len);
            return st::INVALID_DEVICE_REQUEST;
    }
}

}  // namespace pn
