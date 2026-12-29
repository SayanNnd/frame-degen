// Expectations come from docs/validation.md, docs/modes.md and docs/integration.md.
#include "policy.h"
#include "verify.h"
#include <cstdio>
#include <limits>
#include <utility>

using namespace policy;

static int checks = 0, failures = 0;
static uint32_t mode = 0;
static const char* scenario = "";
#define CHECK(x) \
    do { \
        ++checks; \
        if (!(x)) { \
            ++failures; \
            std::printf("%s:%d: mode %u, %s: %s\n", __FILE__, __LINE__, mode, scenario, #x); \
        } \
    } while (0)

using Results = std::vector<Result>;

static Results good(const Batch& b) {
    Results r;
    for (uint32_t i = 1; i < b.mode; ++i) r.push_back({b.source, b.epoch, b.serial, i, true, true, true, 0});
    return r;
}

// Submits a healthy batch and checks both the reset request and the verdict.
static void step(History& h, uint64_t source, uint32_t m, Verdict want, bool cut = false) {
    const Batch b = h.begin(source, m, cut);
    CHECK(b.reset == (want == Verdict::Seeding));
    CHECK(h.finish(b, good(b)) == want);
}

static void seedThenAdmit(History& h, uint64_t source, uint32_t m) {
    step(h, source, m, Verdict::Seeding);
    step(h, source + 1, m, Verdict::Admit);
    step(h, source + 2, m, Verdict::Admit);
}

static void capability() {
    scenario = "capability";
    const struct { bool supported; std::optional<uint32_t> reported; uint32_t highest; } rows[] = {
        {false, {}, 0}, {false, 5, 0}, {true, {}, 2}, {true, 0, 2}, {true, 1, 2}, {true, 2, 3},
        {true, 3, 4}, {true, 4, 5}, {true, 5, 6}, {true, 6, 6}, {true, UINT32_MAX, 6}};
    for (const auto& row : rows) {
        const uint32_t maxGen = maxGenerated(row.supported, row.reported);
        for (uint32_t m : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, UINT32_MAX}) {
            mode = m;
            CHECK(modeAvailable(m, maxGen) == (m >= 2 && m <= row.highest));
        }
    }
    for (uint32_t m : {0u, 1u, 7u}) {
        mode = m;
        History h;
        for (uint64_t source = 1; source <= 3; ++source) {
            const Batch b = h.begin(source, m, false);
            CHECK(h.finish(b, good(b)) != Verdict::Admit);
        }
    }
}

static void corruptResults() {
    using Corrupt = void (*)(Results&, size_t);
    const struct { const char* name; Corrupt apply; } rows[] = {
        {"evaluation or submission failed", [](Results& r, size_t i) { r[i].evaluated = false; }},
        {"fence stale, timeout or device removed", [](Results& r, size_t i) { r[i].completed = false; }},
        {"map failed", [](Results& r, size_t i) { r[i].read = false; }},
        {"nothing recorded", [](Results& r, size_t i) { r[i] = {}; }},
        {"old source", [](Results& r, size_t i) { --r[i].source; }},
        {"future source", [](Results& r, size_t i) { ++r[i].source; }},
        {"mismatched epoch", [](Results& r, size_t i) { --r[i].epoch; }},
        {"mismatched serial", [](Results& r, size_t i) { --r[i].serial; }},
        {"index zero", [](Results& r, size_t i) { r[i].index = 0; }},
        {"index past the count", [](Results& r, size_t i) { r[i].index = uint32_t(r.size() + 1); }},
        {"index missing", [](Results& r, size_t i) { r.erase(r.begin() + i); }},
        {"index repeated", [](Results& r, size_t i) { r.insert(r.begin() + i, Result(r[i])); }},
        {"index replaced by a neighbor", [](Results& r, size_t i) { r[i] = r.size() > 1 ? r[i ? i - 1 : 1] : Result{}; }},
        {"out of order", [](Results& r, size_t i) {
            if (r.size() > 1) std::swap(r[i], r[(i + 1) % r.size()]);
            else r[i].index = 2;
        }},
    };
    for (const auto& row : rows)
        for (size_t i = 0; i < mode - 1; ++i) {
            scenario = row.name;
            History h;
            seedThenAdmit(h, 1, mode);
            const Batch b = h.begin(4, mode, false);
            Results r = good(b);
            row.apply(r, i);
            CHECK(h.finish(b, r) != Verdict::Admit);
            scenario = "recovery after a corrupt batch";
            CHECK(h.finish(b, good(b)) != Verdict::Admit);
            seedThenAdmit(h, 5, mode);
        }

    scenario = "previous zeros reused";
    History h;
    step(h, 1, mode, Verdict::Seeding);
    const Batch old = h.begin(2, mode, false);
    CHECK(h.finish(old, good(old)) == Verdict::Admit);
    const Batch b = h.begin(3, mode, false);
    CHECK(h.finish(b, good(old)) != Verdict::Admit);
}

static void disableBytes() {
    scenario = "disable byte";
    for (size_t i = 0; i < mode - 1; ++i)
        for (int value = 1; value <= 255; ++value) {
            History h;
            seedThenAdmit(h, 1, mode);
            const Batch b = h.begin(4, mode, false);
            Results r = good(b);
            r[i].disable = uint8_t(value);
            CHECK(h.finish(b, r) != Verdict::Admit);
            // A completed evaluation is the new seed, no forced reset.
            step(h, 5, mode, Verdict::Admit);
        }

    scenario = "no reset loop after a disabled reset batch";
    History h;
    const Batch b = h.begin(1, mode, false);
    Results r = good(b);
    for (Result& x : r) x.disable = 1;
    CHECK(b.reset && h.finish(b, r) != Verdict::Admit);
    step(h, 2, mode, Verdict::Admit);
    step(h, 3, mode, Verdict::Admit);
}

static void discontinuities() {
    const uint32_t other = mode == 6 ? 2 : mode + 1;
    const struct { const char* name; uint64_t source; uint32_t mode; bool cut, invalidate; } rows[] = {
        {"cut", 4, mode, true, false},          {"missing source", 5, mode, false, false},
        {"repeated source", 3, mode, false, false}, {"source went back", 1, mode, false, false},
        {"mode change", 4, other, false, false}, {"pause or reconfiguration", 4, mode, false, true}};
    for (const auto& row : rows) {
        scenario = row.name;
        History h;
        seedThenAdmit(h, 1, mode);
        if (row.invalidate) h.invalidate();
        step(h, row.source, row.mode, Verdict::Seeding, row.cut);
        step(h, row.source + 1, row.mode, Verdict::Admit);
        step(h, row.source + 2, row.mode, Verdict::Admit);
    }

    scenario = "invalidated while pending";
    History h;
    seedThenAdmit(h, 1, mode);
    const Batch pending = h.begin(4, mode, false);
    h.invalidate();
    CHECK(!h.current(pending));
    CHECK(h.finish(pending, good(pending)) != Verdict::Admit);
    seedThenAdmit(h, 5, mode);

    scenario = "mode switch while pending";
    for (uint32_t next = kMinMode; next <= kMaxMode; ++next) {
        if (next == mode) continue;
        History s;
        seedThenAdmit(s, 1, mode);
        const Batch old = s.begin(4, mode, false);
        const Batch fresh = s.begin(5, next, false);
        CHECK(fresh.reset && !s.current(old));
        CHECK(s.finish(old, good(old)) != Verdict::Admit);
        CHECK(s.finish(fresh, good(fresh)) == Verdict::Seeding);
        CHECK(s.finish(old, good(old)) != Verdict::Admit);
        step(s, 6, next, Verdict::Admit);
    }
}

using Trace = std::vector<verify::Sample>;
constexpr uint32_t kMaxHold = 5;

// Two epochs of 60 pixel steps with a held seed batch between them.
static Trace cleanTrace() {
    Trace t;
    for (uint64_t source = 2; source <= 8; ++source) {
        const uint64_t epoch = source < 5 ? 1 : 2;
        const double x = 300 + 60.0 * double(source - (epoch == 1 ? 2 : 5));
        if (source == 5) {
            t.push_back({source, epoch, mode});
            continue;
        }
        for (uint32_t i = 1; i < mode; ++i)
            t.push_back({source, epoch, mode, i, true, false, false, x + 60.0 * i / mode, x, x + 60});
    }
    return t;
}

static void analyzer() {
    using Inject = void (*)(Trace&);
    constexpr size_t at = 1; // inside the first epoch for every mode
    const struct { const char* name; Inject apply; } rows[] = {
        {"previous source shown", [](Trace& t) { t[at].matchesPrevious = true; t[at].matchesCandidate = false; t[at].center = t[at].previousX; }},
        {"current source shown", [](Trace& t) { t[at].matchesCurrent = true; t[at].matchesCandidate = false; t[at].center = t[at].currentX; }},
        {"candidate equals a source", [](Trace& t) { t[at].matchesCurrent = true; }},
        {"center on previous endpoint", [](Trace& t) { t[at].center = t[at].previousX; }},
        {"center on current endpoint", [](Trace& t) { t[at].center = t[at].currentX; }},
        {"black flash", [](Trace& t) { t[at].matchesCandidate = false; t[at].center = -1; }},
        {"black candidate", [](Trace& t) { t[at].center = -1; }},
        {"unclassifiable center", [](Trace& t) { t[at].center = std::numeric_limits<double>::quiet_NaN(); }},
        {"viewer overwritten", [](Trace& t) { t[at].matchesCandidate = false; }},
        {"freeze with advancing trace", [](Trace& t) { for (size_t i = at; i < t.size(); ++i) t[i].center = t[0].center; }},
        {"freeze as endless hold", [](Trace& t) { t.resize(at); t.resize(at + kMaxHold + 1); }},
        {"nothing shown", [](Trace& t) { t.assign(1, {}); }},
        {"empty trace", [](Trace& t) { t.clear(); }},
        {"duplicated sample", [](Trace& t) { t.insert(t.begin() + at, verify::Sample(t[at])); }},
        {"duplicated index, moving image", [](Trace& t) { t[at].source = t[at - 1].source; t[at].index = t[at - 1].index; }},
        {"duplicated image, moving index", [](Trace& t) { t[at].center = t[at - 1].center; }},
        {"shuffled samples", [](Trace& t) { std::swap(t[at], t[at - 1]); }},
        {"shuffled indices, moving image", [](Trace& t) { std::swap(t[at].source, t[at - 1].source); std::swap(t[at].index, t[at - 1].index); }},
        {"old epoch after a newer one", [](Trace& t) { t.back().epoch = 1; }},
        {"old source after a newer one, new epoch", [](Trace& t) { for (auto& s : t) if (s.epoch == 2) s.source -= 5; }},
        {"index outside the mode", [](Trace& t) { t[mode - 2].index = mode; }},
        {"source exposed during a hold", [](Trace& t) { for (auto& s : t) if (!s.index) s.matchesCurrent = true; }},
    };
    scenario = "clean trace";
    CHECK(verify::analyze(cleanTrace(), kMaxHold).empty());
    Trace held = cleanTrace();
    held.insert(held.begin() + at, kMaxHold, verify::Sample{});
    scenario = "longest legitimate hold";
    CHECK(verify::analyze(held, kMaxHold).empty());
    for (const auto& row : rows) {
        scenario = row.name;
        Trace t = cleanTrace();
        row.apply(t);
        CHECK(!verify::analyze(t, kMaxHold).empty());
    }
}

int main() {
    scenario = "overlay";
    CHECK(screen({}) == Screen::Images);
    CHECK(screen({true, true}) == Screen::Hold);
    for (const Overlay& o : {Overlay{false}, Overlay{true, true, false}, Overlay{true, false, true, true}, Overlay{false, true, true, false, 9}})
        CHECK(screen(o) == Screen::Game); // off, alt-tab and minimize always win
    CHECK(screen({true, false, true, false, 0.2}) == Screen::Images); // a cut
    CHECK(screen({true, false, true, false, 1.5}) == Screen::Failing);

    capability();
    for (mode = kMinMode; mode <= kMaxMode; ++mode) {
        scenario = "reset then two healthy inputs";
        History h;
        seedThenAdmit(h, 1, mode);
        corruptResults();
        disableBytes();
        discontinuities();
        analyzer();
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
