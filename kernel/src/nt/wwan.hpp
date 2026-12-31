// \Device\WwanProt: virtual WWAN/MBB protocol device for WwanSvc and wwanprotdim.dll.
#pragma once
#include <memory>
#include <string>

#include "../file.hpp"
#include "../syscall.hpp"

namespace pn {

std::shared_ptr<File> wwan_open(const std::u16string& device);
NTSTATUS wwan_ioctl(Call& c, const std::shared_ptr<File>& f, u32 code, u64 in, u32 in_len, u64 out, u32 out_len);

}  // namespace pn
