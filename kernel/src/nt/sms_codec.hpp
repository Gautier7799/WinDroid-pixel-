// The bytes of the WWAN SMS interface: what \Device\WwanProt answers and what it takes, without any kernel state,
// so that the layouts can be checked on a computer (kernel/tests/host/sms_codec_test.cpp).
//
// The shapes are those of the Windows WWAN miniport interface (wwan.h, NDIS_WWAN_*):
//
//   NDIS_WWAN_SMS_CONFIGURATION   Header(4) uStatus(4) ScAddress(16) SmsFormat(4) ulMaxMessageIndex(4)
//   NDIS_WWAN_SMS_READ            Header(4) uStatus(4) Flag(4) ulSmsRecordCount(4) records
//   NDIS_WWAN_SMS_RECEIVE         Header(4) uStatus(4) Flag(4) ulSmsRecordCount(4) records
//   WWAN_SMS_RECORD               SmsFormat(4) ulSmsRecordSize(4) ulPduSize(4) Pdu(ulPduSize) + padding to 4
//   NDIS_WWAN_SMS_SEND            Header(4) SmsFormat(4) ulSmsSendDataSize(4)? Pdu
//   NDIS_WWAN_SMS_SEND_STATUS     Header(4) uStatus(4) ulMessageReference(4) ulNetworkErrorCode(4)
//
// The status codes are the ones the binaries carry in one table (0x40041000..0x40041019 in both wwansvc.dll and
// wwanprotdim.dll): 0x4004100E configuration, 0x4004100F read, 0x40041010 send, 0x40041011 delete, 0x40041012 status,
// 0x40041013 a message that arrived by itself.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pn::sms {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kStatusConfiguration = 0x4004100Eu;
constexpr u32 kStatusRead = 0x4004100Fu;
constexpr u32 kStatusSend = 0x40041010u;
constexpr u32 kStatusDelete = 0x40041011u;
constexpr u32 kStatusStoreStatus = 0x40041012u;
constexpr u32 kStatusReceive = 0x40041013u;

// WWAN_SMS_FORMAT: PDU is the only one a GSM network uses.
constexpr u32 kFormatPdu = 0u;
// WWAN_SMS_FLAG / WWAN_SMS_RECEIVE_FLAG values.
constexpr u32 kFlagAll = 0u;
constexpr u32 kFlagIndex = 1u;
constexpr u32 kFlagNew = 2u;
// WWAN_STATUS: success, and "the device does not support this".
constexpr u32 kWwanStatusSuccess = 0u;
constexpr u32 kWwanStatusNoDeviceSupport = 8u;
constexpr u32 kWwanStatusSmsOperationNotSupported = 15u;

// A PDU that a phone can hold: 140 bytes for one message, 164 for a concatenated one, plus what a network may add.
constexpr size_t kMaxPdu = 176;
// WCHAR ScAddress[8] in the configuration answer: the SMSC of the SIM, as the app read it.
constexpr size_t kScAddressBytes = 16;

struct Record {
    u32 index = 0;
    std::vector<u8> pdu;
};

inline void put_u32(std::vector<u8>& v, u32 x) {
    v.push_back(static_cast<u8>(x & 0xFF));
    v.push_back(static_cast<u8>((x >> 8) & 0xFF));
    v.push_back(static_cast<u8>((x >> 16) & 0xFF));
    v.push_back(static_cast<u8>((x >> 24) & 0xFF));
}

inline void patch_header_size(std::vector<u8>& v) {
    const u32 n = static_cast<u32>(v.size() & 0xFFFFu);
    v[2] = static_cast<u8>(n & 0xFF);
    v[3] = static_cast<u8>((n >> 8) & 0xFF);
}

// NDIS_OBJECT_HEADER of the WWAN structs: type 0x80, revision 1.
inline void put_header(std::vector<u8>& v) {
    v.push_back(0x80);
    v.push_back(1);
    v.push_back(0);
    v.push_back(0);
}

// A record as the miniport answers it: format, its own size, the size of the PDU, the PDU, and padding to four bytes.
inline void put_record(std::vector<u8>& v, const Record& r) {
    const size_t start = v.size();
    put_u32(v, kFormatPdu);
    put_u32(v, 0);  // ulSmsRecordSize, patched below
    put_u32(v, static_cast<u32>(r.pdu.size()));
    v.insert(v.end(), r.pdu.begin(), r.pdu.end());
    while ((v.size() - start) % 4) v.push_back(0);
    const u32 size = static_cast<u32>(v.size() - start);
    v[start + 4] = static_cast<u8>(size & 0xFF);
    v[start + 5] = static_cast<u8>((size >> 8) & 0xFF);
    v[start + 6] = static_cast<u8>((size >> 16) & 0xFF);
    v[start + 7] = static_cast<u8>((size >> 24) & 0xFF);
}

// The answer to OID_WWAN_SMS_CONFIGURATION: the SMSC in UTF-16, as a phone number in digits.
inline std::vector<u8> configuration(const char* sc_digits, u32 max_index) {
    std::vector<u8> v;
    put_header(v);
    put_u32(v, kWwanStatusSuccess);
    const size_t sc_start = v.size();
    for (size_t i = 0; i < kScAddressBytes / 2; ++i) {
        char16_t c = 0;
        if (sc_digits) {
            size_t n = 0;
            while (sc_digits[n] && n < kScAddressBytes / 2) ++n;
            if (i < n) c = static_cast<char16_t>(static_cast<unsigned char>(sc_digits[i]));
        }
        v.push_back(static_cast<u8>(c & 0xFF));
        v.push_back(static_cast<u8>((c >> 8) & 0xFF));
    }
    (void)sc_start;
    put_u32(v, kFormatPdu);
    put_u32(v, max_index);
    patch_header_size(v);
    return v;
}

// A list of records, for the answer to OID_WWAN_SMS_READ and for a message that arrived by itself.
inline std::vector<u8> records_payload(u32 flag, const std::vector<Record>& records) {
    std::vector<u8> v;
    put_header(v);
    put_u32(v, kWwanStatusSuccess);
    put_u32(v, flag);
    put_u32(v, static_cast<u32>(records.size()));
    for (const Record& r : records) put_record(v, r);
    patch_header_size(v);
    return v;
}

// The answer to OID_WWAN_SMS_DELETE, and to anything that only has to say that it worked.
inline std::vector<u8> status_only() {
    std::vector<u8> v;
    put_header(v);
    put_u32(v, kWwanStatusSuccess);
    patch_header_size(v);
    return v;
}

// The answer to OID_WWAN_SMS_SEND: which message the network took, and why it did not take it.
inline std::vector<u8> send_status(u32 message_reference, u32 network_error, u32 wwan_status = kWwanStatusSuccess) {
    std::vector<u8> v;
    put_header(v);
    put_u32(v, wwan_status);
    put_u32(v, message_reference);
    put_u32(v, network_error);
    patch_header_size(v);
    return v;
}

// A PDU, either as bytes or as hexadecimal digits. Only a whole SMS-SUBMIT is taken: the first octet of a TPDU says
// what it is, and 0x01 and 0x41 are the two forms of a message to send (with and without a validity period).
inline bool decode_body(const u8* body, size_t body_len, std::vector<u8>& pdu) {
    pdu.clear();
    if (!body || body_len == 0 || body_len > 2 * kMaxPdu) return false;
    bool hex = body_len % 2 == 0;
    for (size_t i = 0; hex && i < body_len; ++i) {
        const u8 c = body[i];
        hex = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
    }
    if (hex) {
        auto nibble = [](u8 c) -> u8 {
            if (c >= '0' && c <= '9') return static_cast<u8>(c - '0');
            if (c >= 'A' && c <= 'F') return static_cast<u8>(c - 'A' + 10);
            return static_cast<u8>(c - 'a' + 10);
        };
        for (size_t i = 0; i + 1 < body_len; i += 2) pdu.push_back(static_cast<u8>((nibble(body[i]) << 4) | nibble(body[i + 1])));
    } else {
        pdu.assign(body, body + body_len);
    }
    if (pdu.empty() || pdu.size() > kMaxPdu) {
        pdu.clear();
        return false;
    }
    if ((pdu[0] & 0x03) != 0x01) {
        pdu.clear();
        return false;
    }
    return true;
}

// OID_WWAN_SMS_SEND carries NDIS_WWAN_SMS_SEND: the header, the format, and the PDU as the SmsSendData union holds it.
// Which of the wrappers is there is not the same for every driver and every build: wwanprotdim strips the NDIS header for
// some OIDs, and the union may or may not start with its size. So each shape that a request could have is tried in turn,
// and the first one that leaves a whole SMS-SUBMIT behind wins. A PDU written out in hexadecimal, which is what a modem
// takes as text, is accepted too.
inline bool parse_send_request(const u8* data, size_t len, u32& format, std::vector<u8>& pdu) {
    format = kFormatPdu;
    pdu.clear();
    if (!data || len == 0) return false;
    // {header?, format, size?, pdu}
    static constexpr bool kHeader[2] = {true, false};
    static constexpr bool kSize[2] = {true, false};
    for (bool header : kHeader) {
        for (bool sized : kSize) {
            size_t off = 0;
            if (header) {
                if (len < 4 || data[0] != 0x80 || data[1] != 1) continue;
                off = 4;
            }
            if (len < off + 4) continue;
            u32 fmt = 0;
            std::memcpy(&fmt, data + off, 4);
            if (fmt != kFormatPdu) continue;
            off += 4;
            u32 size = static_cast<u32>(len - off);
            if (sized) {
                if (len < off + 4) continue;
                std::memcpy(&size, data + off, 4);
                off += 4;
                if (size == 0 || off + size > len) continue;
            }
            if (off >= len) continue;
            const u8* body = data + off;
            const size_t body_len = size <= len - off ? size : len - off;
            if (decode_body(body, body_len, pdu)) return true;
            pdu.clear();
        }
    }
    // Nothing but the PDU itself.
    return decode_body(data, len, pdu);
}

}  // namespace pn::sms
