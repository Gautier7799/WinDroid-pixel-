// Checks the lines that carry a call between Windows and the app, on the computer that builds the kernel:
//   kernel/tests/host/run.sh
#include <cstdio>
#include <string>

#include "../../src/nt/call_lines.hpp"

using namespace pn::call_lines;

static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

static void test_manage_commands() {
    // End call, and the commands a dialler sends around it, end a call on Android.
    CHECK(manage_action(2) == Action::kHangup);
    CHECK(manage_action(3) == Action::kHangup);
    CHECK(manage_action(8) == Action::kHangup);
    CHECK(manage_action(9) == Action::kHangup);
    CHECK(manage_action(10) == Action::kAnswer);
    CHECK(manage_action(11) == Action::kAnswer);
    // Hold and everything else has no counterpart Android lets an app call: refused, never pretended.
    CHECK(manage_action(4) == Action::kUnsupported);
    CHECK(manage_action(0) == Action::kUnsupported);
    CHECK(manage_action(99) == Action::kUnsupported);
}

static void test_dial_digits() {
    const char16_t plain[] = u"+491710000001";
    CHECK(dial_digits(plain, 13) == "+491710000001");

    // A space would split the line into fields, so it is dropped, and so is every other mark a number cannot carry.
    const char16_t spaced[] = u"+49 171 000 001";
    CHECK(dial_digits(spaced, 16) == "+49171000001");
    const char16_t marks[] = u"*100#,#";
    CHECK(dial_digits(marks, 8) == "*100##");
    const char16_t letters[] = u"CALL me";
    CHECK(dial_digits(letters, 7).empty());

    // Nothing at all is a number that must not be dialled: the caller refuses it before the line is sent.
    CHECK(dial_digits(nullptr, 0).empty());
    const char16_t zero[] = u"";
    CHECK(dial_digits(zero, 0).empty());

    // A long number is cut where the buffer of the app ends, not where the line breaks.
    const char16_t many[] = u"1234567890123456789012345678901234567890123456";
    CHECK(dial_digits(many, 46).size() == 40);
}

static void test_request_lines() {
    CHECK(request_line(Action::kDial, 1, 7, "+491710000001") == "s C dial 1 7 +491710000001");
    CHECK(request_line(Action::kAnswer, 0, 8) == "s C answer 0 8");
    CHECK(request_line(Action::kHangup, 1, 9) == "s C hangup 1 9");
}

static void test_parse_result() {
    CallResult r;
    CHECK(parse_call_result("1 7 ok", r));
    CHECK(r.slot == 1 && r.token == 7 && r.ok);
    CHECK(parse_call_result("0 8 fail", r));
    CHECK(r.slot == 0 && r.token == 8 && !r.ok);
    // Anything but "ok" is a refusal: an answer Windows was not given must never read as one.
    CHECK(parse_call_result("0 8 yes", r));
    CHECK(!r.ok);
    CHECK(!parse_call_result("0 8", r));
    CHECK(!parse_call_result("", r));
    CHECK(!parse_call_result(nullptr, r));
}

static void test_parse_state() {
    std::uint32_t slot = 9, status = 9;
    CHECK(parse_call_state("0 3", slot, status));
    CHECK(slot == 0 && status == 3);
    CHECK(parse_call_state("1 5", slot, status));
    CHECK(slot == 1 && status == 5);
    CHECK(!parse_call_state("0", slot, status));
    CHECK(!parse_call_state(nullptr, slot, status));
}

static void test_status_of_android() {
    CHECK(call_status_of(1) == 3u);  // ringing
    CHECK(call_status_of(2) == 4u);  // off the hook
    CHECK(call_status_of(0) == 5u);  // idle
    CHECK(call_status_of(42) == 5u);
}

int main() {
    test_manage_commands();
    test_dial_digits();
    test_request_lines();
    test_parse_result();
    test_parse_state();
    test_status_of_android();
    if (failures == 0) std::printf("call_lines: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
