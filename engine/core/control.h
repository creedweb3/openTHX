// Control protocol: line-delimited JSON on 127.0.0.1:<port>, one client at a
// time, status pushed every 200 ms (see control_server in control.cpp).
#pragma once

#include <atomic>
#include <string>

#include "engine.h"
#include "settings.h"

namespace openthx {

std::string status_json(State &st);

// Serve the control port until `quit`; "quit" from the client sets it.
void control_server(State &st, AudioBackend &audio, int port, std::atomic<bool> &quit);

}  // namespace openthx
