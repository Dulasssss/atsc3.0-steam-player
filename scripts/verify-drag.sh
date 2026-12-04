#!/usr/bin/env bash
set -euo pipefail

if (($# != 3)); then
    printf 'Usage: %s PATH_TO_ATSC3_PLAYER ROUTE_PCAP EVIDENCE_DIRECTORY\n' "$0" >&2
    exit 2
fi
app=$(realpath "$1")
pcap=$(realpath "$2")
mkdir -p "$3"
out=$(realpath "$3")
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cat > "$tmp/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(pcap_drag_test LANGUAGES CXX)
find_package(Qt6 REQUIRED COMPONENTS Widgets)
add_executable(pcap-drag drag.cpp)
target_link_libraries(pcap-drag PRIVATE Qt6::Widgets)
CMAKE
cat > "$tmp/drag.cpp" <<'CPP'
#include <QApplication>
#include <QDrag>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QTimer>
#include <QUrl>

class Source final : public QLabel {
public:
    explicit Source(QString file) : QLabel("Drag sample"), file_(file) {
        setWindowTitle("PCAP transfer");
        resize(150, 70);
        move(1110, 90);
    }
protected:
    void mouseMoveEvent(QMouseEvent* event) override {
        if (!(event->buttons() & Qt::LeftButton) || sent_) return;
        sent_ = true;
        auto* mime = new QMimeData;
        mime->setUrls({QUrl::fromLocalFile(file_)});
        QDrag drag(this);
        drag.setMimeData(mime);
        qInfo("Qt drag result=%d", int(drag.exec(Qt::CopyAction)));
        QTimer::singleShot(20000, this, &QWidget::close);
    }
private:
    QString file_;
    bool sent_ = false;
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Source source(QString::fromUtf8(argv[1]));
    source.show();
    return app.exec();
}
CPP
cmake -S "$tmp" -B "$tmp/build" -G Ninja > "$out/drag-source-build.log" 2>&1
cmake --build "$tmp/build" -j2 >> "$out/drag-source-build.log" 2>&1
export LIBGL_ALWAYS_SOFTWARE=1
xvfb-run -a -s '-screen 0 1340x760x24 +extension GLX' bash -s -- "$app" "$pcap" "$tmp/build/pcap-drag" "$out" <<'DISPLAY'
set -euo pipefail
out=$4
"$1" --autoplay 7 > "$out/player.log" 2>&1 &
player=$!
"$3" "$2" > "$out/drag.log" 2>&1 &
dragger=$!
trap 'kill "$player" "$dragger" 2>/dev/null || true' EXIT
target=$(timeout 10 xdotool search --sync --onlyvisible --pid "$player" | sed -n '1p')
source_window=$(timeout 10 xdotool search --sync --onlyvisible --pid "$dragger" | sed -n '1p')
xdotool windowfocus "$source_window" mousemove --window "$source_window" 35 25 mousedown 1
xdotool mousemove --window "$source_window" 65 25
sleep .5
xdotool mousemove --window "$target" 420 150
sleep .4
xdotool mousemove --window "$target" 480 220
sleep .4
xdotool mouseup 1
deadline=$((SECONDS+15))
until grep -q 'video frame rendered; backend_running=1' "$out/player.log"; do
    if ! kill -0 "$player" 2>/dev/null || ((SECONDS >= deadline)); then
        ffmpeg -nostdin -v error -f x11grab -video_size 1340x760 -i "$DISPLAY" -frames:v 1 -y "$out/failure.png" || :
        cat "$out/player.log" "$out/drag.log"
        exit 1
    fi
    sleep .2
done
grep 'Qt drag result=1' "$out/drag.log"
grep -E 'capture opened|video frame rendered' "$out/player.log"
xdotool windowfocus "$target" key ctrl+q
wait "$player"
kill "$dragger" 2>/dev/null || true
wait "$dragger" || true
trap - EXIT
DISPLAY
