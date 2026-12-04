# ATSC 3.0 File Player

离线打开 Ethernet PCAP，读取 SLT 节目列表，选择 ROUTE 或 MMT 节目并播放视频。桌面版使用 Qt 6 和内嵌 libmpv，命令行版可调用 FFplay、输出 fMP4 到 stdout，或提取 MP4 文件。

## 在 Ubuntu 22.04 x86_64 构建

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config curl libpcap-dev libpcre2-dev \
  libxml2-dev libssl-dev zlib1g-dev ffmpeg qt6-base-dev libqt6opengl6-dev libgl-dev libmpv-dev
bash scripts/build-linux.sh
```

脚本获取并校验固定的 libatsc3 源码归档，只构建项目实际使用的库目标。使用本地固定源码时，将 `LIBATSC3_SOURCE` 指向它的 `src` 目录。设置 `ATSC3_BUILD_DESKTOP=OFF` 可只构建 CLI，此时可省去 Qt、OpenGL 和 libmpv 开发包。

使用 Ubuntu x86_64 二进制包时，安装以下运行依赖，解压后启动 `bin/atsc3-player`。

```sh
sudo apt-get install libpcap0.8 libpcre2-8-0 libxml2 libssl3 zlib1g \
  libqt6widgets6 libqt6openglwidgets6 libmpv1 ffmpeg
```

## 打开和播放

```sh
build/atsc3-player
build/atsc3-player --autoplay 7 /path/to/T_ROUTE.pcap
build/atsc3-cli list /path/to/T_ROUTE.pcap --json
build/atsc3-cli play /path/to/20180405_tr_mmt_60s.pcap --service 4
build/atsc3-cli extract /path/to/T_ROUTE.pcap --service 7 --out /tmp/service-7.mp4
```

桌面版支持文件选择、拖放、节目列表、播放、暂停和停止。双击节目可播放，播放中点击另一节目可切换。空格暂停或继续，Esc 停止，带音轨的节目显示音量控制。CLI 发现节目默认扫描抓包前 10 秒。可用 `--full-scan` 扫描整个文件，或在有重复 Service ID 时用 `--bsid` 指定广播流。实时播放按抓包时间送入数据，媒体保留相对时间轴。可用 `--stdout` 将 fMP4 交给其他播放器。

## 验收和范围

```sh
bash scripts/verify-player.sh ./build/atsc3-cli /path/to/samples
```

目前支持 Ethernet IPv4 UDP、ROUTE 视频和 AAC、MMT 视频 MPU/MFU。PCAPNG 文件要有相同的 Ethernet 链路类型。MMT 音轨、跨协议混合 Service、时间跳转、丢包 FEC 修复、DRM、原始 ALP 和 STLTP 属于后续兼容性范围。主样本及多节目样本的来源和实际信令分别见 `samples/manifest.json` 和 `samples/supplemental.json`。实测帧数和桌面操作见 [验收记录](docs/poc01a-report.md)。
