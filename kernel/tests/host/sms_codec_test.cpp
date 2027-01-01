// Checks the bytes the virtual WwanProt device answers and takes, on the computer that builds the kernel:
//   kernel/tests/host/run.sh
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/nt/sms_codec.hpp"

using namespace pn::sms;

static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

static u32 u32_at(const std::vector<u8>& v, size_t off) {
    return static_cast<u32>(v[off]) | (static_cast<u32>(v[off + 1]) << 8) | (static_cast<u32>(v[off + 2]) << 16) |
           (static_cast<u32>(v[off + 3]) << 24);
}

static void test_configuration() {
    const auto v = configuration("+491710000001", 7);
    // header(4) + uStatus(4) + ScAddress(16) + SmsFormat(4) + ulMaxMessageIndex(4), the 0x18-byte body wwansvc reads.
    CHECK(v.size() == 32);
    CHECK(v[0] == 0x80 && v[1] == 1);
    CHECK(u32_at(v, 2) == 32);      // the header size covers the whole answer
    CHECK(u32_at(v, 4) == 0);       // uStatus
    CHECK(v[8] == '+');             // ScAddress, UTF-16LE
    CHECK(v[9] == 0);
    CHECK(v[10] == '4');
    CHECK(u32_at(v, 8 + 16) == 0);  // SmsFormat = PDU
    CHECK(u32_at(v, 8 + 20) == 7);  // ulMaxMessageIndex
    // No SMSC: the field is empty, not a made-up number.
    const auto empty = configuration("", 0);
    CHECK(empty.size() == 32);
    for (size_t i = 8; i < 8 + 16; ++i) CHECK(empty[i] == 0);
}

static void test_records() {
    Record a{0, {0x01, 0x02, 0x03}};
    Record b{1, {0x04, 0x05, 0x06, 0x07, 0x08}};
    const auto v = records_payload(kFlagNew, {a, b});
    CHECK(u32_at(v, 2) == v.size());
    CHECK(u32_at(v, 4) == 0);       // uStatus
    CHECK(u32_at(v, 8) == kFlagNew);
    CHECK(u32_at(v, 12) == 2);      // count
    size_t off = 16;
    CHECK(u32_at(v, off) == kFormatPdu);
    CHECK(u32_at(v, off + 4) == 16);  // 4 + 4 + 4 + 3, padded to 16
    CHECK(u32_at(v, off + 8) == 3);   // ulPduSize
    CHECK(v[off + 12] == 0x01 && v[off + 14] == 0x03);
    off += 16;
    CHECK(u32_at(v, off) == kFormatPdu);
    CHECK(u32_at(v, off + 4) == 20);  // 4 + 4 + 4 + 5, padded to 20
    CHECK(u32_at(v, off + 8) == 5);
    CHECK(v[off + 12] == 0x04 && v[off + 16] == 0x08);
    CHECK(v.size() == off + 20);
    // An empty list still says how many there are.
    const auto none = records_payload(kFlagAll, {});
    CHECK(none.size() == 16);
    CHECK(u32_at(none, 12) == 0);
}

static void test_send_parse() {
    u32 format = 0;
    std::vector<u8> pdu;
    // SMS-SUBMIT with an NDIS header and a PDU size.
    std::vector<u8> with_header{0x80, 1, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0x01, 0x00, 0x0B, 0x91};
    CHECK(parse_send_request(with_header.data(), with_header.size(), format, pdu));
    CHECK(format == kFormatPdu);
    CHECK(pdu.size() == 4 && pdu[0] == 0x01 && pdu[3] == 0x91);
    // Without a header and without a size: the whole of it is the PDU.
    std::vector<u8> bare{0x41, 0x00, 0x0B, 0x91};
    CHECK(parse_send_request(bare.data(), bare.size(), format, pdu));
    CHECK(pdu.size() == 4 && pdu[0] == 0x41);
    // In hexadecimal, which is how a modem takes it.
    std::string hex = "01000B91";
    CHECK(parse_send_request(reinterpret_cast<const u8*>(hex.data()), hex.size(), format, pdu));
    CHECK(pdu.size() == 4 && pdu[0] == 0x01 && pdu[3] == 0x91);
    // A message that arrived is not a message to send.
    std::vector<u8> deliver{0x04, 0x0B, 0x91};
    CHECK(!parse_send_request(deliver.data(), deliver.size(), format, pdu));
    // Nothing at all.
    CHECK(!parse_send_request(nullptr, 0, format, pdu));
    std::vector<u8> empty;
    CHECK(!parse_send_request(empty.data(), 0, format, pdu));
    // A PDU longer than a phone can hold is refused, not truncated.
    std::vector<u8> huge(4, 0x00);
    huge[0] = 0x01;
    huge.resize(kMaxPdu + 8, 0x11);
    CHECK(!parse_send_request(huge.data(), huge.size(), format, pdu));
}

static void test_status() {
    const auto sent = send_status(42, 0);
    CHECK(sent.size() == 16);
    CHECK(u32_at(sent, 2) == 16);
    CHECK(u32_at(sent, 4) == 0);
    CHECK(u32_at(sent, 8) == 42);
    CHECK(u32_at(sent, 12) == 0);
    const auto refused = send_status(0, 0x1F);
    CHECK(u32_at(refused, 12) == 0x1F);
    const auto only = status_only();
    CHECK(only.size() == 8);
    CHECK(u32_at(only, 2) == 8);
    CHECK(u32_at(only, 4) == 0);
}

int main() {
    test_configuration();
    test_records();
    test_send_parse();
    test_status();
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("sms_codec: all checks passed\n");
    return 0;
}
