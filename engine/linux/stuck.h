// Watch over openTHX's own PipeWire nodes (the engine's filter, and Mode B's
// output filter) as the server reports them. A node the server put in its
// error state stays there: the apps play into openTHX and nothing reaches the
// headphones until the engine is restarted (seen after Bluetooth headphones
// dropped and came back at another rate). A node in error for kStuckMs is
// stuck; the worker then quits with a failure and systemd starts it again.
// A node passing through the error state during a switch is not.
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace openthx {

class StuckWatch {
public:
    static constexpr uint64_t kStuckMs = 1000;

    // The node's state as last reported: in error (with the server's
    // message) or not.
    void seen(uint32_t node, bool error, const std::string &why, uint64_t now_ms) {
        Entry &e = nodes_[node];
        if (!error) {
            e = Entry{};
        } else if (!e.error) {
            e.error = true;
            e.since = now_ms;
            e.why = why;
        }
    }
    // The node is gone, or no longer one of openTHX's.
    void forget(uint32_t node) { nodes_.erase(node); }
    // A node in error for kStuckMs or more: its id and the server's message
    // in `why`; 0 when there is none.
    uint32_t stuck(uint64_t now_ms, std::string *why) const {
        for (auto &[id, e] : nodes_)
            if (e.error && now_ms >= e.since + kStuckMs) {
                if (why) *why = e.why;
                return id;
            }
        return 0;
    }

private:
    struct Entry {
        bool error = false;
        uint64_t since = 0;  // when it went into error
        std::string why;
    };
    std::map<uint32_t, Entry> nodes_;
};

}  // namespace openthx
