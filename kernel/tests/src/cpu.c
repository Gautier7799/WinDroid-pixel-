// What Windows says of the processor: no more than there is (on the VM both that are looked for: 30 AES and SHA, 31 CRC32), and
// nothing that Windows of this build does not know (from 32 on). And what it says of the memory that is built in, from the
// tables of the firmware (Settings, About), and of a network adapter to a program without rights.
// link: ntdll.dll kernelbase.dll
#include "test.h"

IMPORT i32 IsProcessorFeaturePresent(u32);
IMPORT i32 GetPhysicallyInstalledSystemMemory(u64*);
IMPORT i32 GlobalMemoryStatusEx(void*);
IMPORT u32 GetSystemFirmwareTable(u32, u32, void*, u32);
IMPORT u32 EnumSystemFirmwareTables(u32, void*, u32);
IMPORT i32 NtQuerySystemInformation(u32, void*, u32, u32*);
IMPORT HANDLE CreateFileW(const u16*, u32, u32, void*, u32, u32, HANDLE);
IMPORT int DeviceIoControl(HANDLE, u32, void*, u32, void*, u32, u32*, void*);

#define RSMB 0x52534D42u

static void memory(void) {
    u64 kb = 0;
    struct { u32 size, load; u64 total, rest[7]; } now = {.size = 64};
    i32 ok = GetPhysicallyInstalledSystemMemory(&kb);
    GlobalMemoryStatusEx(&now);
    say("memory: %d, %s, %s\n", ok, kb >= now.total >> 10 ? "all that Windows has" : "LESS THAN WINDOWS HAS", kb && kb % 1024 == 0 ? "whole MB" : "NOT WHOLE");

    static u8 b[256];
    u32 ids[2] = {7, 7}, n = EnumSystemFirmwareTables(RSMB, ids, sizeof ids);
    say("tables: %d bytes, %d\n", n, ids[0]);
    memset(b, 0xCC, sizeof b);
    n = GetSystemFirmwareTable(RSMB, 0, 0, 0);
    say("table: %d bytes, with a byte too few %d", n, GetSystemFirmwareTable(RSMB, 0, b, n - 1));
    say(" and %s", b[0] == 0xCC ? "nothing written" : "WRITTEN");
    say(", with room %d, one byte more %s\n", GetSystemFirmwareTable(RSMB, 0, b, sizeof b), b[n] == 0xCC ? "is free" : "IS WRITTEN");
    // {bytes; version; u32 length}, then structures: type, length, handle, fields, strings up to two zeros
    const u32 length = *(u32*)(b + 4), end = 8 + length;
    say("  version %d.%d, %s:", b[1], b[2], end == n ? "the length is right" : "THE LENGTH IS WRONG");
    for (u32 at = 8; at + 4 <= end && b[at + 1] >= 4;) {
        say(" type %d of %d", b[at], b[at + 1]);
        at += b[at + 1];
        while (at + 2 <= end && (b[at] || b[at + 1])) ++at;
        at += 2;
        if (at == end) say(", and the end\n");
    }
    // Others are not there, and a request too short is refused.
    say("  ACPI: %d, a table 1: %d\n", GetSystemFirmwareTable(0x41435049, 0, b, sizeof b), GetSystemFirmwareTable(RSMB, 1, b, sizeof b));
    u32 q[4] = {RSMB, 1, 0, 0}, need = 0;
    i32 s = NtQuerySystemInformation(0x4C, q, 12, &need);
    say("  no room for the question: %x", s);
    s = NtQuerySystemInformation(0x4C, q, 16, &need);
    say(", for the answer: %x, %s\n", s, need == 16 + n && q[3] == n ? "and how much it needs" : "NOT HOW MUCH IT NEEDS");
}

// IOCTL_NDIS_QUERY_SELECTED_STATS: {OID, length, value} for each OID that is known, one after the other. The adapter's address
// is the one that Android gives to all apps, not the phone's.
static void adapter(void) {
    HANDLE h = CreateFileW(L"\\\\.\\GLOBALROOT\\Device\\{504E5400-0000-4000-8000-000057495245}", 0, 3, 0, 3, 0, 0);
    u32 oids[3] = {0x01010102, 0x7777, 0x0001010C}, n = 0;  // OID_802_3_CURRENT_ADDRESS, none, OID_GEN_VENDOR_ID
    static u8 b[64];
    i32 ok = DeviceIoControl(h, 0x17000E, oids, sizeof oids, b, sizeof b, &n, 0);
    say("adapter: %d, %d bytes\n", ok, n);
    for (u32 at = 0; ok && at + 8 <= n;) {
        u32 oid, length;
        memcpy(&oid, b + at, 4), memcpy(&length, b + at + 4, 4);
        say("  %x:", oid);
        for (at += 8; length-- && at < n; ++at) say(" %x", b[at]);
        say("\n");
    }
    memset(b, 0xCC, sizeof b);
    ok = DeviceIoControl(h, 0x17000E, oids, sizeof oids, b, 10, &n, 0);
    say("  no room: %d, error %d, %s\n", ok, GetLastError(), b[10] == 0xCC ? "nothing behind it" : "WRITTEN BEHIND IT");
}

void start(void) {
    say("features:");
    for (u32 i = 0; i < 64; ++i)
        if (IsProcessorFeaturePresent(i)) say(" %d", i);
    say("\n");
    memory();
    adapter();
    ExitProcess(0);
}
