// Which generated images may reach the viewer. No GPU code, see docs/integration.md and docs/modes.md.
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace policy {

constexpr uint32_t kMinMode = 2, kMaxMode = 6;

// supported: device, HAGS, Reflex, NGX and FrameGeneration availability all passed.
// reported: MultiFrameCountMax, empty when the runtime does not define the key.
// Returns 0 when only Off is usable.
inline uint32_t maxGenerated(bool supported, std::optional<uint32_t> reported) {
    if (!supported) return 0;
    return std::max(1u, reported.value_or(1));
}

inline bool modeAvailable(uint32_t mode, uint32_t maxGen) {
    return mode >= kMinMode && mode <= kMaxMode && mode - 1 <= maxGen;
}

// What the host observed for one evaluated index. Defaults are the rejecting values.
struct Result {
    uint64_t source = 0, epoch = 0, serial = 0;
    uint32_t index = 0;
    bool evaluated = false; // evaluation and submission succeeded
    bool completed = false; // fence reached this submission on a healthy device
    bool read = false;      // status readback mapped after completion
    uint8_t disable = 0xFF; // byte zero of the status buffer
};

struct Batch {
    uint64_t source = 0, epoch = 0, serial = 0;
    uint32_t mode = 0;
    bool reset = true;
};

enum class Verdict { Admit, Stale, Incomplete, Seeding, Disabled };

inline const char* name(Verdict v) {
    switch (v) {
    case Verdict::Admit: return "admit";
    case Verdict::Stale: return "stale";
    case Verdict::Incomplete: return "incomplete";
    case Verdict::Seeding: return "seeding";
    case Verdict::Disabled: return "disabled";
    }
    return "unknown";
}

class History {
public:
    // Any discontinuity: cut, pause, mode change, surface loss. Pending batches become stale.
    void invalidate() { ++epoch_; seeded_ = false; }

    Batch begin(uint64_t source, uint32_t mode, bool cut) {
        // A batch abandoned without finish() leaves the feature's history unknown.
        if (cut || pending_ || !seeded_ || source != last_ + 1 || mode != mode_) invalidate();
        mode_ = mode;
        pending_ = true;
        return {source, epoch_, ++serial_, mode, !seeded_};
    }

    bool current(const Batch& b) const { return b.epoch == epoch_ && b.serial == serial_ && b.mode == mode_; }

    Verdict finish(const Batch& b, const std::vector<Result>& results) {
        if (!pending_ || !current(b)) return Verdict::Stale;
        pending_ = false;
        bool complete = modeAvailable(b.mode, kMaxMode - 1) && results.size() == b.mode - 1;
        for (size_t i = 0; complete && i < results.size(); ++i) {
            const Result& r = results[i];
            complete = r.evaluated && r.completed && r.read && r.index == i + 1 &&
                       r.source == b.source && r.epoch == b.epoch && r.serial == b.serial;
        }
        if (!complete) { invalidate(); return Verdict::Incomplete; }
        // The evaluation itself seeds history, even when its image is rejected. Resetting again
        // because a reset batch returned a nonzero byte would loop forever.
        seeded_ = true;
        last_ = b.source;
        if (b.reset) return Verdict::Seeding;
        for (const Result& r : results)
            if (r.disable) return Verdict::Disabled;
        return Verdict::Admit;
    }

private:
    uint64_t epoch_ = 0, serial_ = 0, last_ = 0;
    uint32_t mode_ = 0;
    bool seeded_ = false, pending_ = false;
};

// Window mode covers the game. What should the player see?
struct Overlay {
    bool on = true, paused = false, front = true, minimized = false;
    double holding = 0; // seconds since the first source without an image, 0 after an image
};

enum class Screen {
    Images, // the viewer shows new images
    Hold,   // the viewer keeps its last image and takes no new sources
    Game,   // the viewer is hidden, no new sources
    Failing // the viewer is hidden, but generation continues so that it can return
};

// Longer than any cut needs, short enough that a failing generator does not leave the player with a frozen picture.
constexpr double kHoldLimit = 1;

inline Screen screen(const Overlay& o) {
    if (!o.on || !o.front || o.minimized) return Screen::Game;
    if (o.paused) return Screen::Hold;
    return o.holding > kHoldLimit ? Screen::Failing : Screen::Images;
}

} // namespace policy
