// \Device\WwanProt: virtual WWAN/MBB protocol device for WwanSvc and wwanprotdim.dll.
#pragma once
#include <memory>
#include <string>

#include "../file.hpp"
#include "../syscall.hpp"

namespace pn {

std::shared_ptr<File> wwan_open(const std::u16string& device);

// The lines the app sends about SMS: `sms in <slot> <time> <pdu>` when a message arrives, `sms result <id> <ok|fail>
// <reference> <error>` when Android has answered a message Windows asked to send. False when it is not such a line.
bool wwan_sms_line(const char* text);
NTSTATUS wwan_ioctl(Call& c, const std::shared_ptr<File>& f, u32 code, u64 in, u32 in_len, u64 out, u32 out_len);

}  // namespace pn
