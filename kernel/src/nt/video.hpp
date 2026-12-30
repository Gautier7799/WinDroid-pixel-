// The phone's decoder of videos. Windows' own decoder for H.264 takes no video here: it is one of Microsoft's parts that ask
// for a licence. So there is one of ours for Media Foundation (driver/video), which hands everything to the phone's.
#pragma once
#include "../nt.hpp"

namespace pn {

struct File;

namespace video_decoder {
constexpr char16_t kFile[] = u"pntvideo.dll";
constexpr char16_t kClass[] = u"{B7E2C95A-4D18-4F63-9A7E-0C51D83F6B24}";
}  // namespace video_decoder

void video_registry();  // Media Foundation takes ours first for H.264

NTSTATUS video_ioctl(File& f, u32 code, u64 in, u32 in_len, u64 out, u32 out_len, u64& info);  // \Device\PntVideo

// In the session's host.
void video_host_init();
bool video_wanted();  // a program has wanted to see a film: the app is to have the memory

}  // namespace pn
