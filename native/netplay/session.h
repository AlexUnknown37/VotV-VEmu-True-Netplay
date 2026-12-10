// True netplay: what our mod does on each side, with the network left out (the caller gives a send function and
// hands in what arrives). Messages must arrive complete and in order; a send may be refused and is tried again.
//   'S' a piece of the owner's saved state, packed with miniz  [epoch u32][frame u32][total u32][offset u32] + bytes
//   'L' lines (the controls of some frames)  [epoch u32][first frame u32][count u8] + count x [pad u16 x 4][stick i8 x 16]
//   'C' the owner's state hash at a frame   [epoch u32][frame u32][hash u64]
//   'R' guest to owner: send me a fresh state
#pragma once
#include "netplay_block.h"
#include "miniz.h"
#include <cstring>
#include <deque>
#include <map>
#include <span>
#include <vector>

namespace netplay {
using Bytes = std::vector<uint8_t>;
namespace wire {
template <class T> void Put(Bytes& out, T value) { const auto* p = reinterpret_cast<const uint8_t*>(&value); out.insert(out.end(), p, p + sizeof(T)); }
template <class T> T Get(std::span<const uint8_t> in, size_t at) { T value; std::memcpy(&value, in.data() + at, sizeof(T)); return value; }
}
constexpr size_t StatePiece = 2000; // with our headers, under the 2 KiB the mod sends at once
constexpr size_t LineBytes = 24, LinesAtOnce = 80; // 10 + 80 x 24 bytes: under 2 KiB too
static_assert(LineBytes == sizeof(Line::pad) + sizeof(Line::stick));
constexpr int64_t StateFresh = 300; // a saved state this many frames old still serves a new player (replayed in about 2 s)

class OwnerSide {
public:
    explicit OwnerSide(Block* shared) : block(shared), done(shared->stateDone.load()) {}
    void Join(int slot) { guests[slot] = {}; }
    void Leave(int slot) { guests.erase(slot); }
    void Receive(int slot, std::span<const uint8_t> message) {
        auto found = guests.find(slot);
        // shortcut: no limit on how often a guest may ask; each ask costs one 0.4 MB state at the link's own pace.
        if (found != guests.end() && !message.empty() && message[0] == 'R') found->second.phase = Wait;
    }
    bool Live(int slot) const { auto found = guests.find(slot); return found != guests.end() && found->second.phase == Running; }

    template <class Send> void Tick(Send&& send) { // send(slot, bytes) -> bool
        const uint32_t now = block->epoch.load();
        if (now != epoch) { epoch = now; state.clear(); for (auto& [slot, guest] : guests) guest.phase = Wait; }
        const int64_t head = block->head.load();
        if (asked && block->stateDone.load() != done) {
            done = block->stateDone.load(); asked = false;
            if (block->stateSize && block->stateSize <= StateMax && block->stateEpoch == epoch) {
                // shortcut: packed here, on the mod's tick: about 0.1 s once per join for an N64 state (16.8 MB to 1.5 MB).
                mz_ulong packed = mz_compressBound(block->stateSize);
                state.resize(packed);
                if (mz_compress2(state.data(), &packed, block->state, block->stateSize, 1) == MZ_OK) state.resize(packed); else state.clear();
                stateFrame = block->stateFrame;
            } // else the game changed meanwhile: asked again below
        }
        bool sending = false, waiting = false;
        for (auto& [slot, guest] : guests) { sending |= guest.phase == Sending; waiting |= guest.phase == Wait; }
        if (waiting) {
            if (!state.empty() && head - stateFrame < StateFresh) {
                for (auto& [slot, guest] : guests) if (guest.phase == Wait) guest = {Sending, stateFrame, 0, block->checked.load()};
            } else if (!sending && !asked && !block->stateAsk.load()) { // an ask left over from an earlier guest is let through first
                state.clear(); done = block->stateDone.load(); block->stateAsk.store(1); asked = true;
            }
            // shortcut: one saved state at a time, so a second guest waits while a slow first one is still being sent
            // its state (and falls back to video after 30 s). Give each guest its own copy if three play this way.
        }
        for (auto& [slot, guest] : guests) {
            if (guest.phase == Sending) {
                while (guest.offset < state.size()) {
                    const size_t size = std::min(StatePiece, state.size() - guest.offset);
                    Bytes message{'S'};
                    wire::Put(message, epoch); wire::Put(message, static_cast<uint32_t>(stateFrame));
                    wire::Put(message, static_cast<uint32_t>(state.size())); wire::Put(message, static_cast<uint32_t>(guest.offset));
                    message.insert(message.end(), state.begin() + static_cast<ptrdiff_t>(guest.offset), state.begin() + static_cast<ptrdiff_t>(guest.offset + size));
                    if (!send(slot, message)) break;
                    guest.offset += size;
                }
                if (guest.offset == state.size()) guest.phase = Running;
            }
            if (guest.phase != Running) continue;
            if (head - guest.next > LineCount - 64) { guest.phase = Wait; continue; } // too far behind: its lines are gone
            while (guest.next < head) {
                Bytes message{'L'};
                wire::Put(message, epoch); wire::Put(message, static_cast<uint32_t>(guest.next));
                message.push_back(0);
                int64_t frame = guest.next;
                for (; frame < head && frame - guest.next < static_cast<int64_t>(LinesAtOnce); ++frame) {
                    const Line line = block->lines[frame % LineCount];
                    if (line.epoch != static_cast<uint8_t>(epoch)) break; // the game just changed; the next pass sees the new epoch
                    for (const uint16_t pad : line.pad) wire::Put(message, pad);
                    message.insert(message.end(), &line.stick[0][0], &line.stick[0][0] + sizeof line.stick);
                }
                if (frame == guest.next) break;
                message[9] = static_cast<uint8_t>(frame - guest.next);
                if (!send(slot, message)) break;
                guest.next = frame;
            }
            const int64_t checked = block->checked.load();
            guest.checks = std::max(guest.checks, checked - CheckCount);
            for (; guest.checks < checked; ++guest.checks) {
                const Check check = block->checks[guest.checks % CheckCount];
                if (check.epoch != epoch) continue;
                Bytes message{'C'};
                wire::Put(message, epoch); wire::Put(message, static_cast<uint32_t>(check.frame)); wire::Put(message, check.hash);
                if (!send(slot, message)) break;
            }
        }
    }

private:
    enum Phase { Wait, Sending, Running };
    struct Guest { Phase phase = Wait; int64_t next = 0; size_t offset = 0; int64_t checks = 0; };
    Block* block;
    std::map<int, Guest> guests;
    Bytes state; int64_t stateFrame = 0; // the last saved state, kept for players who join soon after
    bool asked = false; int32_t done;
    uint32_t epoch = 0;
};

class GuestSide {
public:
    explicit GuestSide(Block* shared) : block(shared), done(shared->stateDone.load()) {}
    bool failed = false;   // fell out of step three times: this player should watch through the video instead
    int mismatches = 0;    // state checks that differed, in all
    int compared = 0;      // state checks that were compared, in all
    std::vector<std::pair<uint32_t, int64_t>> differed; // the (epoch, frame) of each check that differed, for the log

    void Receive(std::span<const uint8_t> message) {
        if (message.empty()) return;
        if (message[0] == 'S' && message.size() > 17) {
            const auto offset = wire::Get<uint32_t>(message, 13);
            if (offset == 0) { // a new state: everything older is void
                incoming.clear(); lines.clear(); theirs.clear(); ready = false; awaiting = false; want = false;
                inEpoch = wire::Get<uint32_t>(message, 1); inFrame = wire::Get<uint32_t>(message, 5); inTotal = wire::Get<uint32_t>(message, 9);
            }
            const bool sameState = wire::Get<uint32_t>(message, 1) == inEpoch && wire::Get<uint32_t>(message, 5) == inFrame && wire::Get<uint32_t>(message, 9) == inTotal;
            if (offset != incoming.size() || !sameState || inTotal > StateMax || incoming.size() + message.size() - 17 > inTotal) {
                incoming.clear(); ready = false; want = true; return;
            }
            incoming.insert(incoming.end(), message.begin() + 17, message.end());
            ready = incoming.size() == inTotal;
        } else if (message[0] == 'L' && message.size() >= 10 && message.size() == 10 + size_t(message[9]) * LineBytes) {
            if (!incoming.empty() && !ready) { incoming.clear(); want = true; } // lines never follow half a state: its rest was lost
            if (lines.size() >= 4000) { lines.clear(); want = true; } // the game here stood still for minutes
            lines.emplace_back(message.begin(), message.end());
        } else if (message[0] == 'C' && message.size() == 17) {
            if (theirs.size() < 256) theirs.push_back({wire::Get<uint32_t>(message, 5), wire::Get<uint64_t>(message, 9), wire::Get<uint32_t>(message, 1), 0});
        }
    }

    template <class Send> void Tick(Send&& send) { // send(bytes) -> bool, to the owner
        if (want && !awaiting && send(Bytes{'R'})) { want = false; awaiting = true; }
        if (loading) {
            if (block->stateDone.load() == done) return; // the wrapper has not loaded it yet
            done = block->stateDone.load(); loading = false;
            if (!block->epoch.load()) want = true; // the core refused the state
        }
        if (ready) {
            if (block->stateAsk.load()) return;
            mz_ulong size = StateMax;
            if (mz_uncompress(block->state, &size, incoming.data(), static_cast<mz_ulong>(incoming.size())) != MZ_OK) {
                incoming.clear(); ready = false; want = true; return; // damaged or too big: ask for another
            }
            block->stateSize = static_cast<uint32_t>(size); block->stateFrame = inFrame; block->stateEpoch = inEpoch;
            done = block->stateDone.load(); block->stateAsk.store(1);
            loading = true; ready = false; incoming.clear();
            return;
        }
        if (!incoming.empty()) return; // a state is on its way; the lines after it wait
        const uint32_t epoch = block->epoch.load();
        while (!lines.empty()) {
            const auto& message = lines.front();
            const auto first = static_cast<int64_t>(wire::Get<uint32_t>(message, 5));
            bool full = false;
            if (wire::Get<uint32_t>(message, 1) == epoch && epoch) {
                for (int i = 0; i < message[9]; ++i) {
                    const int64_t frame = first + i, head = block->head.load();
                    if (frame < head) continue; // written on an earlier pass
                    if (frame > head) { want = true; break; } // a gap: cannot happen on an ordered link
                    if (frame - block->frame.load() >= LineCount - 1) { full = true; break; } // the game here is not running
                    const size_t at = 10 + size_t(i) * LineBytes;
                    Line line{{}, static_cast<uint8_t>(epoch), 0};
                    for (unsigned port = 0; port < Ports; ++port) line.pad[port] = wire::Get<uint16_t>(message, at + port * 2);
                    std::memcpy(line.stick, message.data() + at + sizeof line.pad, sizeof line.stick);
                    block->lines[frame % LineCount] = line;
                    block->head.store(frame + 1);
                }
            } // else: lines of a game state this player never loaded
            if (full) break;
            lines.pop_front();
        }
        while (!theirs.empty() && !awaiting) {
            const Check check = theirs.front();
            if (check.epoch == epoch) {
                const int64_t checked = block->checked.load();
                const Check* mine = nullptr;
                // newest first: after a repair the frames since the fresh state are run, and checked, a second time
                for (int64_t n = checked - 1; n >= std::max<int64_t>(0, checked - CheckCount) && !mine; --n) {
                    const Check& candidate = block->checks[n % CheckCount];
                    if (candidate.frame == check.frame && candidate.epoch == epoch) mine = &candidate;
                }
                if (!mine && block->frame.load() <= check.frame) break; // not there yet
                if (mine) {
                    ++compared;
                    if (mine->hash == check.hash) { if (++good >= 30) strikes = 0; }
                    else {
                        ++mismatches; good = 0; want = true; theirs.clear();
                        if (differed.size() < 64) differed.emplace_back(epoch, check.frame);
                        if (++strikes >= 3) failed = true;
                        break;
                    }
                }
            }
            theirs.pop_front();
        }
    }

private:
    Block* block;
    Bytes incoming; uint32_t inEpoch = 0; int64_t inFrame = 0; size_t inTotal = 0; // a state being received
    bool ready = false, loading = false; int32_t done;
    bool want = false, awaiting = false; // a fresh state is needed; it was asked for
    std::deque<Bytes> lines;
    std::deque<Check> theirs;
    int strikes = 0, good = 0;
};
}
