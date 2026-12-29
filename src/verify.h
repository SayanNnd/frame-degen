// Classifies recorded viewer writes against the evidence rules in docs/validation.md.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace verify {

// One source interval, measured from the pixels read back just before Present.
struct Sample {
    uint64_t source = 0, epoch = 0;
    uint32_t mode = 2, index = 0;   // index 0 is a hold, nothing was written to the viewer
    bool matchesCandidate = false;  // viewer bytes equal the admitted candidate
    bool matchesPrevious = false;   // viewer bytes equal the previous source frame
    bool matchesCurrent = false;    // viewer bytes equal the current source frame
    double center = -1;             // measured object center X, negative when not found
    double previousX = 0, currentX = 0;
};

// Returns one line per fault, empty for a pass. The scene moves right within an epoch.
// maxHold is the longest legitimate run of holds.
inline std::vector<std::string> analyze(const std::vector<Sample>& samples, uint32_t maxHold) {
    std::vector<std::string> faults;
    auto fault = [&](const Sample& s, const char* what) {
        faults.push_back("source " + std::to_string(s.source) + " index " + std::to_string(s.index) + ": " + what);
    };
    uint32_t holds = 0;
    uint64_t shown = 0;
    const Sample* last = nullptr;
    for (const Sample& s : samples) {
        if (s.matchesPrevious || s.matchesCurrent) fault(s, "source frame exposed");
        if (s.index == 0) {
            if (++holds == maxHold + 1) fault(s, "motion did not resume");
            continue;
        }
        holds = 0;
        ++shown;
        if (s.index >= s.mode) fault(s, "index outside the mode");
        if (!s.matchesCandidate) fault(s, "viewer differs from the admitted candidate");
        if (!(s.center >= 0)) fault(s, "object not found, frame unclassified");
        else if (s.center <= s.previousX || s.center >= s.currentX) fault(s, "object not between the endpoints");
        if (last && last->epoch > s.epoch) fault(s, "older epoch shown after a newer one");
        if (last && last->epoch < s.epoch && last->source >= s.source) fault(s, "older source shown in a newer epoch");
        if (last && last->epoch == s.epoch) {
            if (last->source == s.source && last->index == s.index) fault(s, "duplicated index");
            else if (last->source > s.source || (last->source == s.source && last->index > s.index)) fault(s, "out of order");
            if (s.center >= 0 && s.center <= last->center) fault(s, "no forward motion");
        }
        last = &s;
    }
    if (!shown) faults.push_back("no generated image was shown");
    return faults;
}

} // namespace verify
