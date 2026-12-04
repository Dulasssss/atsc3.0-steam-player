#!/usr/bin/env bash
set -euo pipefail

if (($# != 3)); then
    printf 'Usage: %s PATH_TO_ATSC3_PLAYER SAMPLE_DIRECTORY EVIDENCE_DIRECTORY\n' "$0" >&2
    exit 2
fi
app=$(realpath "$1")
samples=$(realpath "$2")
mkdir -p "$3"
out=$(realpath "$3")

export LIBGL_ALWAYS_SOFTWARE=1
xvfb-run -a -s '-screen 0 1120x710x24 +extension GLX' bash -s -- "$app" "$samples" "$out" <<'DISPLAY'
set -euo pipefail
app=$1
samples=$2
out=$3

wait_log() {
    local line=$1 minimum=$2 until=$((SECONDS + 24))
    while (($(grep -Fc "$line" "$log" || true) < minimum)); do
        if ! kill -0 "$pid" 2>/dev/null || ((SECONDS >= until)); then
            cat "$log" >&2
            return 1
        fi
        sleep .2
    done
}
wait_exit() {
    local until=$((SECONDS + 8))
    while kill -0 "$pid" 2>/dev/null && ((SECONDS < until)); do sleep .2; done
    ! kill -0 "$pid" 2>/dev/null
    wait "$pid"
}

for mode in route mmt; do
    if [[ "$mode" == route ]]; then file=T_ROUTE.pcap; service=7; else file=20180405_tr_mmt_60s.pcap; service=4; fi
    log="$out/$mode.log"
    "$app" --autoplay "$service" "$samples/$file" > "$log" 2>&1 &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || true' EXIT
    wait_log 'video frame rendered; backend_running=1' 1
    window=$(xdotool search --onlyvisible --pid "$pid" | head -1)
    xdotool windowfocus "$window" key space
    wait_log 'ATSC 3.0 pause=1' 1
    pausedBefore=$(grep -Fc 'ATSC 3.0 pause=0' "$log" || true)
    xdotool key space
    wait_log 'ATSC 3.0 pause=0' "$((pausedBefore + 1))"
    sleep 1
    ffmpeg -nostdin -v error -f x11grab -video_size 1120x710 -i "$DISPLAY" -frames:v 1 -y "$out/$mode.png"
    xdotool key Escape
    deadline=$((SECONDS + 5))
    while [[ -n $(cat "/proc/$pid/task/$pid/children") ]] && ((SECONDS < deadline)); do sleep .2; done
    test -z "$(cat "/proc/$pid/task/$pid/children")"
    xdotool key alt+p
    wait_log 'video frame rendered; backend_running=1' 2
    xdotool key ctrl+q
    wait_exit
    trap - EXIT
    printf '%s: rendered, paused, resumed, stopped, restarted, closed\n' "$mode"
done

if [[ -f "$samples/multiplex_atsc3.pcap" ]]; then
    export ALSA_CONFIG_PATH="$out/alsa-null.conf"
    printf 'pcm.!default { type null }\n' > "$ALSA_CONFIG_PATH"
    log="$out/multiplex.log"
    "$app" --autoplay 2 "$samples/multiplex_atsc3.pcap" > "$log" 2>&1 &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || true' EXIT
    wait_log 'video frame rendered; backend_running=1' 1
    first=$(cat "/proc/$pid/task/$pid/children")
    first=${first%% *}
    tr '\000' ' ' < "/proc/$first/cmdline" > "$out/selected-2.txt"
    grep -Fq -- '--service 2' "$out/selected-2.txt"
    window=$(xdotool search --onlyvisible --pid "$pid" | head -1)
    xdotool windowfocus "$window"
    sleep .5
    ffmpeg -nostdin -v error -f x11grab -video_size 1120x710 -i "$DISPLAY" -frames:v 1 -y "$out/multiplex-aac.png"
    xdotool mousemove --window "$window" 120 170 click 1
    wait_log 'video frame rendered; backend_running=1' 2
    second=$(cat "/proc/$pid/task/$pid/children")
    second=${second%% *}
    test "$first" != "$second"
    ! kill -0 "$first" 2>/dev/null
    tr '\000' ' ' < "/proc/$second/cmdline" > "$out/selected-4.txt"
    grep -Fq -- '--service 4' "$out/selected-4.txt"
    sleep .5
    ffmpeg -nostdin -v error -f x11grab -video_size 1120x710 -i "$DISPLAY" -frames:v 1 -y "$out/multiplex.png"
    xdotool key ctrl+q
    wait_exit
    trap - EXIT
    printf 'X01: Service 2 to 4, rendered both and recycled the first backend\n'
fi
DISPLAY
