// Rolling rates and timings for the stats panel. No GPU code. Times are in seconds, missing data is nullopt.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace meter {

constexpr double kWindow = 2, kMinimum = 0.25; // a rate over less time than the minimum means little

class Rolling {
public:
    void start(double now) { start_ = now; }
    void add(double now, double value = 0) { trim(now); entries_.push_back({now, value}); }

    // Events per second. Zero once events stop, empty until enough time has passed.
    std::optional<double> rate(double now) {
        if (!start_ || now - *start_ < kMinimum) return {};
        trim(now);
        return double(entries_.size()) / std::min(kWindow, now - *start_);
    }

    std::optional<double> average(double now) {
        trim(now);
        if (entries_.empty()) return {};
        double sum = 0;
        for (const auto& e : entries_) sum += e.second;
        return sum / double(entries_.size());
    }

    // Nearest rank, so the result is always a measured value.
    std::optional<double> percentile(double now, double p) {
        trim(now);
        if (entries_.empty()) return {};
        std::vector<double> values;
        for (const auto& e : entries_) values.push_back(e.second);
        const size_t rank = size_t(std::max(1.0, std::ceil(p / 100 * double(values.size())))) - 1;
        std::nth_element(values.begin(), values.begin() + rank, values.end());
        return values[rank];
    }

private:
    void trim(double now) { while (!entries_.empty() && entries_.front().first <= now - kWindow) entries_.pop_front(); }
    std::optional<double> start_;
    std::deque<std::pair<double, double>> entries_;
};

inline std::string number(std::optional<double> value, const char* missing = "n/a") {
    if (!value) return missing;
    char text[32];
    snprintf(text, sizeof text, "%.1f", *value);
    return text;
}

inline std::optional<double> sum(std::optional<double> a, std::optional<double> b) {
    if (!a || !b) return {};
    return *a + *b;
}

} // namespace meter
