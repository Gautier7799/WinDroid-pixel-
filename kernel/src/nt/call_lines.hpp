// The lines that carry a call between Windows and the app, and the request fields they come from, without any kernel
// state: so that the protocol can be checked on a computer (kernel/tests/host/call_lines_test.cpp).
//
//   s C dial <slot> <token> <number>     Windows asked for a call; the app places it with Android Telecom
//   s C answer <slot> <token>            Windows asked to take the ringing call
//   s C hangup <slot> <token>            Windows asked to end the call
//   C callres <slot> <token> ok|fail     Android placed, took or ended it, or refused
//   C call <slot> <3|4|5>                Android's Telecom: 3 ringing, 4 off the hook, 5 no call any more
//
// A dial is answered only after `callres ok`, never when the line is sent: the call exists when Telecom took it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace pn::call_lines {

// What Windows asked RIL_ManageCalls to do. Only these have a counterpart Android lets an app call; hold and the rest
// are refused rather than pretended.
enum class Action { kDial, kAnswer, kHangup, kUnsupported };

// RIL_ManageCalls' dwCommand, as it arrives from a live phone: end call 3, and the commands a dialler sends around it.
inline Action manage_action(std::uint32_t command) {
    switch (command) {
        case 2u:
        case 3u:
        case 8u:
        case 9u: return Action::kHangup;
        case 10u:
        case 11u: return Action::kAnswer;
        default: return Action::kUnsupported;
    }
}

// Only what a dialler may pass on: digits and the marks a number can carry. Everything else, a space too, is dropped,
// because the number travels in a line whose fields are separated by spaces.
inline std::string dial_digits(const char16_t* text, std::size_t len, std::size_t max = 40) {
    std::string out;
    if (text == nullptr) return out;
    for (std::size_t i = 0; i < len && text[i]; ++i) {
        const char16_t ch = text[i];
        if ((ch >= u'0' && ch <= u'9') || ch == u'+' || ch == u'*' || ch == u'#') {
            if (out.size() < max) out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

inline const char* action_name(Action a) {
    switch (a) {
        case Action::kDial: return "dial";
        case Action::kAnswer: return "answer";
        case Action::kHangup: return "hangup";
        case Action::kUnsupported: return "?";
    }
    return "?";
}

// The line the app is told to act on. `dial` carries the number; `answer` and `hangup` carry none.
inline std::string request_line(Action a, std::uint32_t slot, std::uint32_t token, const std::string& number = {}) {
    std::string out = std::string("s C ") + action_name(a) + " " + std::to_string(slot) + " " + std::to_string(token);
    if (a == Action::kDial) out += " " + number;
    return out;
}

struct CallResult {
    std::uint32_t slot = 0;
    std::uint32_t token = 0;
    bool ok = false;
};

// `callres <slot> <token> ok|fail`, the prefix already removed. False when the line does not say all three.
inline bool parse_call_result(const char* text, CallResult& out) {
    unsigned slot = 0, token = 0;
    char result[8] = {};
    if (text == nullptr || std::sscanf(text, "%u %u %7s", &slot, &token, result) != 3) return false;
    out.slot = slot;
    out.token = token;
    out.ok = std::strcmp(result, "ok") == 0;
    return true;
}

// `call <slot> <status>`, the prefix already removed. False when the line does not say both.
inline bool parse_call_state(const char* text, std::uint32_t& slot, std::uint32_t& status) {
    unsigned s = 0, st = 0;
    if (text == nullptr || std::sscanf(text, "%u %u", &s, &st) != 2) return false;
    slot = s;
    status = st;
    return true;
}

// What Telecom's three states mean to Windows: ringing, off the hook, and no call.
inline std::uint32_t call_status_of(int android_state) {
    switch (android_state) {
        case 1: return 3u;   // CALL_STATE_RINGING
        case 2: return 4u;   // CALL_STATE_OFFHOOK
        default: return 5u;  // CALL_STATE_IDLE
    }
}

}  // namespace pn::call_lines
