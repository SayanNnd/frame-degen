#include "meter.h"

static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("%d: %s\n", __LINE__, #x); } } while (0)

static bool near(std::optional<double> value, double want) { return value && std::abs(*value - want) < 0.6; }

int main() {
    using meter::Rolling;
    Rolling none;
    CHECK(!none.rate(100) && !none.average(100) && !none.percentile(100, 95)); // never started: no data, not zero
    CHECK(meter::number(none.rate(100)) == "n/a" && meter::number(1.25) == "1.2");
    none.start(100);
    CHECK(!none.rate(100.1));     // too early to say
    CHECK(*none.rate(101) == 0);  // running, nothing happened
    CHECK(!meter::sum({}, 1) && *meter::sum(60, 59) == 119);

    // 60 sources a second. Every tenth is held, so it is real but gives no new image.
    Rolling real, ai, held;
    for (Rolling* r : {&real, &ai, &held}) r->start(0);
    double t = 0;
    for (int i = 1; i <= 600; ++i) {
        t = i / 60.0;
        real.add(t);
        (i % 10 ? ai : held).add(t);
        if (i == 60) CHECK(near(real.rate(t), 60) && near(ai.rate(t), 54)); // window not full yet
    }
    CHECK(near(real.rate(t), 60) && near(ai.rate(t), 54) && near(held.rate(t), 6));
    CHECK(near(real.rate(t + 1), 30)); // a stall lowers the rate
    CHECK(*real.rate(t + 5) == 0);

    Rolling ms;
    for (int i = 100; i >= 1; --i) ms.add(1, i);
    CHECK(*ms.average(1) == 50.5 && *ms.percentile(1, 95) == 95 && *ms.percentile(1, 100) == 100);
    ms.add(2.5, 7);
    CHECK(*ms.average(3.1) == 7 && *ms.percentile(3.1, 95) == 7); // the old values have left the window
    CHECK(!ms.average(9));
    std::puts(failures ? "FAIL" : "PASS");
    return failures != 0;
}
