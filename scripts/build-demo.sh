#!/bin/bash
set -euo pipefail
cd /work/third_party/libatsc3-pinned/src
gcc --version | head -1
make --version | head -1
make -j "${JOBS:-4}" "$@" \
    tools/atsc3_listener_metrics_ncurses_httpd_isobmff \
    tools/atsc3_listener_metrics_ncurses \
    tools/atsc3_mmt_listener_to_http_hls_fmp4
for target in atsc3_listener_metrics_ncurses_httpd_isobmff atsc3_listener_metrics_ncurses atsc3_mmt_listener_to_http_hls_fmp4; do
    file "tools/$target"
    resolved=$(ldd "tools/$target")
    printf '%s\n' "$resolved"
    if grep -q 'not found' <<< "$resolved"; then exit 1; fi
done
