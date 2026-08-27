#!/bin/sh
# Host end-to-end tests for the configuration protocol stack. Builds the
# real firmware sources it covers with the same warning wall as the
# firmware, plus stubs for the monitor runtime, then runs the assertions.
set -e
cd "$(dirname "$0")"
FW=../../arduino/r8w_status_monitor
g++ -std=gnu++17 -Wall -Wextra -Werror -I fakes -I "$FW" \
    e2e.cpp fakes/nvs_fake.cpp \
    "$FW/panel_protocol.cpp" "$FW/config_store.cpp" \
    -o /tmp/r8w-host-e2e
# The optional argument tees a request/response transcript, the golden
# corpus for the app's codec-conformance tests:
#   ./run.sh transcript.golden   (then commit the refreshed file)
/tmp/r8w-host-e2e "$@"
