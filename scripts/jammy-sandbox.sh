#!/bin/bash
set -euo pipefail
project="$(cd "$(dirname "$0")/.." && pwd)"
rootfs="$project/environment/ubuntu-jammy"
network=()
capabilities=()
case ${1:-} in
    --network)
        network=(--share-net --ro-bind /etc/resolv.conf /etc/resolv.conf)
        shift
        ;;
    --isolated-replay)
        capabilities=(--cap-add CAP_NET_ADMIN --cap-add CAP_NET_RAW)
        shift
        ;;
esac
exec bwrap --unshare-all --die-with-parent --new-session --clearenv --uid 0 --gid 0 \
    "${capabilities[@]}" --bind "$rootfs" / "${network[@]}" --proc /proc --dev /dev --tmpfs /tmp \
    --dir /work --bind "$project/samples" /work/samples --bind "$project/third_party" /work/third_party \
    --bind "$project/logs" /work/logs --ro-bind "$project/scripts" /work/scripts \
    --bind "$project/artifacts" /work/artifacts --chdir /work \
    --setenv PATH /usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    --setenv HOME /root --setenv LC_ALL C.UTF-8 \
    "$@"
