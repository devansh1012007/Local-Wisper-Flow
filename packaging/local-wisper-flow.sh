#!/bin/sh
# /usr/bin launcher for the packaged daemon/TUI. The binary lives in a private
# lib dir next to its default config/models so GetExeDir() resolves to the
# packaged defaults; /proc/self/exe resolves through this exec to the real
# binary, so no extra lookup logic is needed.
exec /usr/lib/local-wisper-flow/local-wisper-flow "$@"
