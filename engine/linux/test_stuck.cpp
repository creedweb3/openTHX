// Offline check of StuckWatch (stuck.h): when one of openTHX's own nodes
// counts as stuck in the error state, and when it does not. No PipeWire.
//
//   test_stuck     exit 0 when every case passes

#include <cstdio>
#include <string>

#include "stuck.h"

using namespace openthx;

static int failures = 0;

static void expect(bool ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    const uint64_t T = StuckWatch::kStuckMs;
    std::string why;

    {  // nothing reported: nothing stuck
        StuckWatch w;
        expect(w.stuck(10000, &why) == 0, "empty watch is not stuck");
    }
    {  // running nodes are never stuck
        StuckWatch w;
        w.seen(61, false, "", 100);
        w.seen(223, false, "", 100);
        expect(w.stuck(100 + 10 * T, &why) == 0, "running nodes are not stuck");
    }
    {  // in error: stuck only once kStuckMs has passed, with the server's message
        StuckWatch w;
        w.seen(223, true, "error changing node state: Invalid argument", 5000);
        expect(w.stuck(5000, &why) == 0, "not stuck the moment it errs");
        expect(w.stuck(5000 + T - 1, &why) == 0, "not stuck just before kStuckMs");
        why.clear();
        expect(w.stuck(5000 + T, &why) == 223, "stuck at kStuckMs");
        expect(why == "error changing node state: Invalid argument", "the server's message is kept");
    }
    {  // repeated error reports keep the first time (info events repeat)
        StuckWatch w;
        w.seen(223, true, "first", 1000);
        w.seen(223, true, "second", 1900);
        expect(w.stuck(1000 + T, &why) == 223 && why == "first", "a repeated report does not restart the clock");
    }
    {  // passing through error during a switch: back to running in time
        StuckWatch w;
        w.seen(223, true, "x", 1000);
        w.seen(223, false, "", 1000 + T / 2);
        expect(w.stuck(1000 + 10 * T, &why) == 0, "recovered node is not stuck");
        w.seen(223, true, "y", 20000);  // errs again later: its clock starts over
        expect(w.stuck(20000 + T - 1, &why) == 0, "a new error starts a new clock");
        expect(w.stuck(20000 + T, &why) == 223 && why == "y", "and is stuck after kStuckMs");
    }
    {  // a node that goes away (Mode B's output filter on a switch) is forgotten
        StuckWatch w;
        w.seen(61, true, "x", 1000);
        w.forget(61);
        expect(w.stuck(1000 + 10 * T, &why) == 0, "forgotten node is not stuck");
    }
    {  // one stuck node among healthy ones
        StuckWatch w;
        w.seen(223, false, "", 0);
        w.seen(303, true, "out", 0);  // a time of 0 still counts
        expect(w.stuck(T, &why) == 303 && why == "out", "the stuck one is named");
    }

    if (failures) return 1;
    printf("test_stuck: all cases pass\n");
    return 0;
}
