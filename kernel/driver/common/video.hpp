// Between the phone's decoder of videos and Windows': what our decoder for Media Foundation (driver/video) asks the kernel
// (src/nt/video.cpp), and the memory with what is to be decoded and the pictures. The app decodes (Films.kt,
// crates/w10m-camera/src/films.rs), or in tests the session's host only pretends to.
//
// A film has a seat. Windows' side puts pieces into the seat's ring, each a whole coded picture with its head, and the app
// takes them out in turn. The pictures go the other way, each into the next place, and wait there until Windows has taken
// them: none is lost. When Windows jumps in the film it begins a new epoch, and what is of an earlier one is thrown away by
// both. Programs can only read the memory; the kernel writes for them.
#pragma once
#include <stdint.h>

#include <atomic>

namespace video {

constexpr uint32_t kMagic = 0x44495650;  // "PVID"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kSeats = 8;               // films at a time, small pictures of them in a list included
constexpr uint32_t kSeat = 64u << 20;        // bytes for each; what is not used takes no memory
constexpr uint32_t kSeatsAt = 4096;
constexpr uint32_t kSize = kSeatsAt + kSeats * kSeat;
// In a seat:
constexpr uint32_t kRingAt = 4096;
constexpr uint32_t kRing = 4u << 20;
constexpr uint32_t kPicturesAt = kRingAt + kRing;
constexpr uint32_t kPlaces = 4;
constexpr uint32_t kMostPlace = 14u << 20;   // 4096 x 2304 in NV12 fits
constexpr uint32_t kMostSide = 4096;
static_assert(kPicturesAt + kPlaces * kMostPlace <= kSeat);

enum class State : uint32_t {
    None,    // the app has not begun yet
    Runs,
    Failed,  // the phone cannot decode it
};
struct Picture {
    uint64_t time;  // of the piece that it comes from, 100 ns with a sign, cut to whole microseconds
    uint32_t width, height;  // NV12 in the limited range, rows without gaps; 0: no picture, but the end that was asked for
    uint32_t epoch, reserved[3];
};
struct Seat {
    // Windows' side
    std::atomic<uint32_t> film;  // the number of the film that has the seat; 0: none
    uint32_t width, height;      // as the file says
    uint32_t place;              // bytes for each picture
    std::atomic<uint32_t> pid;
    std::atomic<uint32_t> epoch;
    std::atomic<uint32_t> turn;  // a futex: there is something for the app
    std::atomic<uint32_t> small;  // 1: pictures of half the width and height are enough
    std::atomic<uint64_t> fed;    // bytes that have been put into the ring
    std::atomic<uint64_t> taken;  // the number of the last picture that Windows does not need any more
    // The app's
    alignas(64) std::atomic<uint32_t> serves;  // the film that it works for; the seat is free again when this is 0 as well
    std::atomic<State> state;
    std::atomic<uint32_t> back;   // a futex: there is something for Windows
    uint32_t reserved2;
    std::atomic<uint64_t> eaten;  // bytes that have been taken out of the ring
    std::atomic<uint64_t> given;  // the number of the last picture, from 1 on; number n is in n % kPlaces
    alignas(64) Picture pictures[kPlaces];
};
struct Shared {
    uint32_t magic, version, seats, seat;  // set by the kernel, once
    std::atomic<uint32_t> last;  // the number of the last film
    std::atomic<uint32_t> turn;  // a futex for the app: a film has got a seat
};
static_assert(sizeof(Seat) <= kRingAt && sizeof(Picture) == 32 && std::atomic<uint64_t>::is_always_lock_free);

enum class Kind : uint32_t {
    Head,  // the parameter sets that stand before the first picture
    Data,
    End,   // no more will come: all pictures that are still held back are wanted
};
struct Piece {  // the head of each in the ring, in multiples of 8 bytes
    uint32_t bytes;
    Kind kind;
    uint32_t epoch, reserved;
    uint64_t time;
};
static_assert(sizeof(Piece) == 24);

// ---- the device \Device\PntVideo -----------------------------------------------------------------

struct Wish {
    uint32_t width, height;
};
struct Film {
    uint64_t memory;  // where it is for the caller: a Seat
    uint32_t film;
    uint32_t gpu;  // 1: the program draws with the phone's GPU, 0: with the processor
};
struct Feed {
    uint64_t data, time;
    uint32_t bytes;
    Kind kind;
};

constexpr uint32_t code(uint32_t n) { return 0x00220000 | (0x8C0 + n) << 2; }
constexpr uint32_t kStart = code(0);  // Wish -> Film; fails when all seats are taken
constexpr uint32_t kFeed = code(1);   // Feed; fails with ERROR_BUSY while the ring has no room for it
constexpr uint32_t kWait = code(2);   // {uint32_t the last `back` seen}: returns when it is another one, after 100 ms at the latest
constexpr uint32_t kTake = code(3);   // {uint64_t the number of a picture}: it, and those before it, are not needed any more
constexpr uint32_t kFlush = code(4);  // a new epoch
constexpr uint32_t kStop = code(5);
constexpr uint32_t kSmall = code(6);  // from now on the pictures are to be small, until the film ends

}  // namespace video
