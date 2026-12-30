// Films for Windows' programs, decoded by the phone (video.hpp, driver/common/video.hpp).
#include "video.hpp"

#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "../../driver/common/video.hpp"
#include "../deaths.hpp"
#include "../file.hpp"
#include "../fs.hpp"
#include "../log.hpp"
#include "../registry.hpp"
#include "../vm.hpp"
#include "../win32k/gpu.hpp"
#include "../win32k/session.hpp"
#include "../win32k/window.hpp"
#include "../wow/wow.hpp"

namespace pn {
namespace {

using namespace video;

u8* memory() {
    static u8* s = [] {
        void* p = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_SHARED, win32k::kVideoFd, 0);
        return p == MAP_FAILED ? nullptr : static_cast<u8*>(p);
    }();
    return s;
}
Shared& head() { return *reinterpret_cast<Shared*>(memory()); }
constexpr u64 seat_at(u32 n) { return kSeatsAt + static_cast<u64>(n) * kSeat; }
Seat& seat(u32 n) { return *reinterpret_cast<Seat*>(memory() + seat_at(n)); }
u8* bytes_of(Seat& s) { return reinterpret_cast<u8*>(&s); }

void wake(std::atomic<u32>& turn) {
    turn.fetch_add(1);
    syscall(SYS_futex, reinterpret_cast<u32*>(&turn), FUTEX_WAKE, 0x7FFFFFFF, nullptr, nullptr, 0);
}
void wait(std::atomic<u32>& turn, u32 seen, long ms) {
    const timespec most = {0, ms * 1'000'000};
    syscall(SYS_futex, reinterpret_cast<u32*>(&turn), FUTEX_WAIT, seen, &most, nullptr, 0);
}

// Into the ring, over its end. The places are counted in 64 bits and never begin anew.
void put(Seat& s, u64 at, const void* from, u32 n) {
    u8* ring = bytes_of(s) + kRingAt;
    const u32 begin = static_cast<u32>(at % kRing), first = std::min(n, kRing - begin);
    std::memcpy(ring + begin, from, first);
    std::memcpy(ring, static_cast<const u8*>(from) + first, n - first);
}

void leave(Seat& s, u32 film) {
    if (!s.film.compare_exchange_strong(film, 0)) return;
    s.pid = 0;
    wake(s.turn);
}

// What a program holds with its handle: the seat of its film.
struct Viewer {
    std::mutex mu;
    int at = -1;
    u32 film = 0;
    u64 view = 0;
    void stop() {
        if (at >= 0) leave(seat(static_cast<u32>(at)), film);
        at = -1;
        if (view) AddressSpace::get().unmap_view(view);
        view = 0;
    }
    ~Viewer() { stop(); }
};

void close_it(const Death& d) {
    if (!memory()) return;
    for (u32 n = 0; n < kSeats; ++n)
        if (Seat& s = seat(n); d.pid && s.pid == d.pid) leave(s, s.film);
}

NTSTATUS start(Viewer& mine, const Wish& w, Film& out) {
    // Room for whole blocks of 16 x 16: the pictures may be a little larger than the file says.
    const u64 bytes = align_up(w.width, 16) * align_up(w.height, 16) * 3 / 2;
    if (w.width < 16 || w.height < 16 || w.width > kMostSide || w.height > kMostSide || w.width % 2 || w.height % 2 || bytes > kMostPlace) return st::NOT_SUPPORTED;
    mine.stop();
    const u32 place = static_cast<u32>(align_up(bytes, kPage));
    // The film before in a seat needs a moment to go: its decoder is closed first.
    for (int tries = 0; mine.at < 0; ++tries) {
        {
            win32k::UserGuard g;
            for (u32 n = 0; n < kSeats && mine.at < 0; ++n) {
                Seat& s = seat(n);
                if (s.film || s.serves) continue;
                s.width = w.width, s.height = w.height, s.place = place;
                s.epoch = 1, s.small = 0, s.fed = 0, s.taken = 0, s.eaten = 0, s.given = 0, s.state = State::None;
                s.pid = process().pid;
                s.film = mine.film = std::max(++head().last, 1u);
                mine.at = static_cast<int>(n);
            }
        }
        if (mine.at < 0) {
            if (tries == 40) {
                PN_REFUSED("[video] %u films are being decoded already", kSeats);
                return 0xC0000043;  // SHARING_VIOLATION
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    const u64 at = seat_at(static_cast<u32>(mine.at));
    // Nothing of the film before, which may be another program's.
    fallocate(win32k::kVideoFd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(at + kRingAt), kSeat - kRingAt);
    u64 base = 0;
    const NTSTATUS s = AddressSpace::get().map_view(base, kPicturesAt + kPlaces * static_cast<u64>(place), MEM_MAPPED, PAGE_READONLY, win32k::kVideoFd, at, true,
                                                    nullptr, wow::zero_bits());
    if (!nt_success(s)) return mine.stop(), s;
    mine.view = base;
    PN_INFO("[video] film %u: %ux%u, in seat %d", mine.film, w.width, w.height, mine.at);
    wake(head().turn);
    win32k::display().ev.notify_all();  // with the first one the host gives the memory to the app
    out = {base, mine.film, win32k::draws_on_gpu() ? 1u : 0u};
    return st::SUCCESS;
}

NTSTATUS feed(Seat& s, const Feed& f) {
    if (f.bytes > kRing - sizeof(Piece) || (f.kind != Kind::End && !f.bytes)) return st::INVALID_PARAMETER;
    const u64 at = s.fed;
    const u32 all = static_cast<u32>(align_up(sizeof(Piece) + f.bytes, 8));
    if (at + all - s.eaten > kRing) return 0x80000011;  // DEVICE_BUSY
    const Piece p = {f.bytes, f.kind, s.epoch, 0, f.time};
    put(s, at, &p, sizeof p);
    if (f.bytes) put(s, at + sizeof p, gp<void>(f.data), f.bytes);
    s.fed.store(at + all, std::memory_order_release);
    wake(s.turn);
    return st::SUCCESS;
}

// POCKETNT_VIDEO=pattern, for tests: the host pretends to decode. Each piece becomes a grey picture, the first of an epoch
// 17, the next 18 and so on. Two are always held back, as by decoders that put pictures into another order.
void pretend(u32 n) {
    Seat& s = seat(n);
    for (;;) {
        const u32 turn = s.turn, film = s.film;
        if (!film) {
            wait(s.turn, turn, 900);
            continue;
        }
        s.serves = film, s.state = State::Runs;
        std::vector<Picture> held;
        u32 epoch = 0;
        u8 grey = 16;
        while (s.film == film) {
            const u32 now = s.turn;
            if (epoch != s.epoch) epoch = s.epoch, held.clear(), grey = 16;
            Piece p{};
            const bool some = s.fed.load(std::memory_order_acquire) != s.eaten;
            if (some) std::memcpy(&p, bytes_of(s) + kRingAt + s.eaten % kRing, 8), std::memcpy(&p.epoch, bytes_of(s) + kRingAt + (s.eaten + 8) % kRing, 8),
                std::memcpy(&p.time, bytes_of(s) + kRingAt + (s.eaten + 16) % kRing, 8);
            const bool room = s.given - s.taken < kPlaces, end = some && p.kind == Kind::End && p.epoch == epoch;
            if (room && !held.empty() && (held.size() > 2 || end)) {
                const u64 number = s.given + 1;
                Picture& p = s.pictures[number % kPlaces] = held.front();
                held.erase(held.begin());
                if (s.small) p.width = p.width / 4 * 2, p.height = p.height / 4 * 2;
                u8* to = bytes_of(s) + kPicturesAt + number % kPlaces * s.place;
                std::memset(to, ++grey, p.width * p.height);
                std::memset(to + p.width * p.height, 128, p.width * p.height / 2);
                s.given = number;
                wake(s.back);
            } else if (some && held.size() < 3 && (!end || room)) {
                if (end) s.pictures[(s.given + 1) % kPlaces] = {0, 0, 0, epoch, {}}, ++s.given;
                if (p.kind == Kind::Data && p.epoch == epoch) held.push_back({p.time, s.width, s.height, epoch, {}});
                s.eaten += align_up(sizeof p + p.bytes, 8);
                wake(s.back);
            } else {
                wait(s.turn, now, 100);
            }
        }
        s.serves = 0;
    }
}

bool g_test = false;

}  // namespace

NTSTATUS video_ioctl(File& f, u32 code, u64 in, u32 in_len, u64 out, u32 out_len, u64& info) {
    if (!memory()) return st::NO_MEMORY;
    {
        std::lock_guard lk(f.mu);
        if (!f.state) f.state = std::make_shared<Viewer>();
    }
    auto& mine = *static_cast<Viewer*>(f.state.get());
    std::unique_lock lk(mine.mu);
    if (code == kStart) {
        if (in_len < sizeof(Wish) || out_len < sizeof(Film)) return st::INVALID_PARAMETER;
        Film film = {};
        const NTSTATUS s = start(mine, *gp<Wish>(in), film);
        if (nt_success(s)) *gp<Film>(out) = film, info = sizeof film;
        return s;
    }
    if (mine.at < 0) return 0xC0000184;  // INVALID_DEVICE_STATE
    Seat& s = seat(static_cast<u32>(mine.at));
    if (code == kFeed && in_len >= sizeof(Feed)) return feed(s, *gp<Feed>(in));
    if (code == kWait && in_len >= 4) {
        const u32 seen = *gp<u32>(in);
        lk.unlock();
        if (s.back == seen) wait(s.back, seen, 100);
        return st::SUCCESS;
    }
    if (code == kTake && in_len >= 8) {
        const u64 number = *gp<u64>(in);
        if (number < s.taken || number > s.given) return st::INVALID_PARAMETER;
        s.taken = number;
        return wake(s.turn), st::SUCCESS;
    }
    if (code == kFlush) return s.epoch.fetch_add(1), wake(s.turn), st::SUCCESS;
    if (code == kSmall) return s.small = 1, st::SUCCESS;
    if (code == kStop) return mine.stop(), st::SUCCESS;
    return st::INVALID_DEVICE_REQUEST;
}

// Media Foundation looks for a decoder in Classes\MediaFoundation\Transforms, of which 32-bit programs have one of their own, and
// takes the one that Preferred names for a format before all others. Windows' own stays as it is.
void video_registry() {
    const std::u16string id = video_decoder::kClass, bare = id.substr(1, id.size() - 2);  // without the braces
    for (const bool arm32 : {false, true}) {
        const std::u16string system = arm32 ? u"SysArm32" : u"System32";
        if (access(path_on_c(u"\\Windows\\" + system + u"\\" + video_decoder::kFile).c_str(), F_OK) != 0) continue;
        const std::u16string classes = std::u16string(u"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes\\") + (arm32 ? u"WowAA32Node\\" : u""), all = classes + u"MediaFoundation\\Transforms\\";
        const auto cls = reg_make(classes + u"CLSID\\" + id + u"\\InprocServer32");
        reg_set_text(cls, u"", u"%SystemRoot%\\System32\\" + std::u16string(video_decoder::kFile), reg::REG_EXPAND_SZ);  // wow64.dll makes SysArm32 of it
        reg_set_text(cls, u"ThreadingModel", u"Both");
        const auto ours = reg_make(all + bare);
        reg_set_text(ours, u"", u"H.264 decoder of the phone");
        // MFMediaType_Video and the format, whose GUIDs begin with four letters and are the same behind them.
        auto type = [&](const char16_t* name, const char* format) {
            static constexpr u8 kRest[12] = {0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
            u8 v[32];
            std::memcpy(v, "vids", 4), std::memcpy(v + 4, kRest, 12), std::memcpy(v + 16, format, 4), std::memcpy(v + 20, kRest, 12);
            if (ours) reg_set_value(*ours, name, reg::REG_BINARY, v, sizeof v);
        };
        type(u"InputTypes", "H264");
        type(u"OutputTypes", "NV12");
        reg_make(all + u"Categories\\d6c02d4b-6833-45b4-971a-05a4b04bab91\\" + bare);  // video decoders
        reg_set_text(reg_make(all + u"Preferred"), u"{34363248-0000-0010-8000-00AA00389B71}", id);
    }
}

void video_host_init() {
    on_death(close_it);
    const char* test = std::getenv("POCKETNT_VIDEO");
    if (!test || !*test || !memory()) return;
    g_test = true;
    for (u32 n = 0; n < kSeats; ++n) std::thread(pretend, n).detach();
}

bool video_wanted() { return !g_test && memory() && head().last; }

}  // namespace pn
