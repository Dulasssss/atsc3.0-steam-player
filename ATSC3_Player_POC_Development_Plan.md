# ATSC 3.0 File Player — 开发计划与 POC 01

> 版本：0.1 · 2026-12-03 · 面向个人业余开发及 AI Coding Agent
>
> 项目定位：像 VLC 一样打开 ATSC 3.0 文件，发现 Service，选择节目，持续播放 MMT 或 ROUTE 媒体。不以专业码流分析仪为第一目标。
>
> 验证状态：本文基于公开源码、项目文档和公开测试流目录制定；尚未实际下载完整 PCAP、编译或播放。命令分为已查证的上游入口和待实现的本项目接口，不能将计划当作已完成的实测报告。

## 1. 目标与技术决策

最终用户操作：拖入文件 → 自动发现 Service → 点击节目 → 播放 → 切换节目。解析过程不等待整个文件处理完毕，不要求先转换成完整 MP4。

第一开发平台选择 Ubuntu 22.04 x86_64（可在现有 EPYC 服务器上进行 CLI 开发；有图形桌面的 Linux 或虚拟机用于播放窗口验证）。Windows/macOS 延后。若服务器无桌面，先使用 FFmpeg 解码验证，随后在图形环境观察视频。不要修改主机 GPU/ROCm 驱动，也不需要真实 Tuner、HAL 或 SDR。

| 层 | 初期选型 | 理由 |
|---|---|---|
| 输入 | libpcap，Ethernet IPv4 UDP multicast PCAP | 先统一输入，避免物理层复杂性 |
| 信令与传输 | libatsc3 | 复用 LLS/SLT、MMTP、ROUTE/LCT 及媒体恢复 |
| 原版验证 | ncurses demo + FFplay + Bento4 | 先证明上游已具备的双协议能力 |
| 自有 Backend | C/C++17、CMake、CLI | 与 UI 分离，便于回归测试 |
| 自有播放输出 | 首先外部 FFplay/mpv；随后 libmpv | 不重写解码和渲染 |
| UI | Qt 6 / C++ | POC 02 才引入 |
| 缓存 | 每个播放会话独立的临时目录 + 有界内存队列 | 容易观察、验证及排查媒体问题 |

**POC 01 的定义：** 对两份真实、非 DRM 的 PCAP（MMT 与 ROUTE 各一份），首先跑通上游参考工具，再证明独立 CLI 可以读取文件、发现 Service、选择 Service、持续输出可解码媒体。最后以真实日志和解码结果验收。第一阶段不要求 GUI、完整音频兼容、Seek、STLTP/raw ALP、DRM、字幕、广播应用或混合传输 Service。

## 2. 测试流：优先下载这些文件

### 2.1 首选：GPAC / Télécom Paris 测试库

目录已查阅，包含如下实际列出的文件。文件大小为网站显示的近似值，协议根据目录或文件名初步判断，仍须在下载后通过实际信令确认。它们来自 2018 年，可能存在早期版本信令、缺包或非当前规范行为。

| ID | 文件 | 大小 | 用途 | 直接下载 |
|---|---|---:|---|---|
| R01 | `T_ROUTE.pcap` | 95 MB | 第一份 ROUTE 测试流 | [下载](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/T_ROUTE.pcap) |
| M01 | `20180405_tr_mmt_60s.pcap` | 57 MB | 第一份 MMT 测试流 | [下载](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/mmt/20180405_tr_mmt_60s.pcap) |
| X01 | `multiplex_atsc3.pcap` | 241 MB | 多 Service 验证候选（需确认实际节目数量及协议） | [下载](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/multiplex_atsc3.pcap) |
| R02 | `2018-03-28_st_adi_600s.pcap` | 81 MB | 补充回归候选，实际协议和内容待识别 | [下载](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/2018-03-28_st_adi_600s.pcap) |

来源：[主目录](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/) · [MMT 子目录](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/mmt/)。建议首先仅下载 R01、M01，总计约 152 MB（另需预留解封装空间）。

### 2.2 备用来源

| 来源 | 用途 / 注意事项 |
|---|---|
| [Airwavz Captures](https://redzonereceiver.tv/captures) | 汇总第三方下载入口，包括 2025 年 ATSC InterOp RSAT 流；后者不是已确认的双协议 A/V 样本，不作为首测 |
| [原作者 MMT/ROUTE PCAP 仓库](https://github.com/jjustman/atsc-3.0-mmt-pcaps) | README 推荐来源，但本次无法访问；早期部分 capture 有 MFU loss，不能依赖该地址作为唯一来源 |
| [原作者 STLTP PCAP 仓库](https://github.com/jjustman/atsc3_stltp_pcaps) | 后续 STLTP 测试候选；本次未验证具体文件能否完整下载和播放 |
| [Wireshark SampleCaptures](https://wiki.wireshark.org/SampleCaptures) | 可找 ALC/LCT/ROUTE/MMTP 小样本用于协议单测；不能默认具备完整节目 |

遵守各测试流来源的使用条款；不要把大型 PCAP 或未经授权的媒体内容提交到 Git。建议以 URL、SHA-256 和本地检测结果记录测试数据。

### 2.3 下载与环境初始化

以下命令在 Ubuntu bash 运行。建议使用普通用户；仅安装系统包和隔离网络配置需要 sudo。

```bash
sudo apt update
sudo apt install -y git curl ca-certificates build-essential cmake ninja-build \
  pkg-config libpcap-dev libncurses-dev libmicrohttpd-dev libssl-dev zlib1g-dev \
  ffmpeg mpv tcpreplay tcpdump tshark iproute2 file ripgrep jq

export WORK="$HOME/atsc3-player"
mkdir -p "$WORK"/{samples,third_party,artifacts,logs,scripts}
cd "$WORK/samples"
BASE=https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap
curl -fL --retry 3 -C - -o T_ROUTE.pcap "$BASE/T_ROUTE.pcap"
curl -fL --retry 3 -C - -o 20180405_tr_mmt_60s.pcap "$BASE/mmt/20180405_tr_mmt_60s.pcap"
# 可选：多节目候选
# curl -fL --retry 3 -C - -o multiplex_atsc3.pcap "$BASE/multiplex_atsc3.pcap"
sha256sum ./*.pcap | tee SHA256SUMS
file ./*.pcap
capinfos ./*.pcap | tee "$WORK/logs/capinfos.txt"
```

首次生成的 SHA256SUMS 是本地基线，不是发布者提供的真实性校验值。若下载出现错误页、HTML 或 Git LFS pointer，禁止当作 PCAP 使用。`curl -C -` 依赖服务器支持 Range；若续传失败，删除不完整文件再下载。

### 2.4 不运行 libatsc3 也能做的预检

```bash
cd "$WORK"
for f in samples/*.pcap; do
  echo "=== $f ==="
  tshark -n -r "$f" -q -z conv,udp
  tshark -n -r "$f" -Y 'ip.dst == 224.0.23.60 && udp.dstport == 4937' \
    -T fields -e frame.number -e frame.time_relative -e ip.src -e udp.length | head -20
  tshark -n -r "$f" -Y 'frame.cap_len < frame.len' \
    -T fields -e frame.number | head -10
done | tee logs/pcap-preflight.txt
```

LLS 常用目标组播 `224.0.23.60:4937`。如果没找到，不要直接判定为坏流：可能是 STLTP、raw IP 链路类型、纯媒体流、缺失 LLS、早期测试格式等。检查 `capinfos` 的封装类型、抓包起止时间、截断、IP/UDP 统计。必要时用 Wireshark GUI 查看真实 payload，普通 Wireshark 不一定能完整解析 ATSC 3.0 私有协议；项目的 Wireshark dissector 可作为补充。首轮只接受能明确获得 SLT 且具有可解码视频的样本；否则替换样本并保留失败记录。

每个样本建立 `samples/manifest.json` 条目：URL、SHA256、文件大小、链路类型、捕获时长、是否找到 LLS、实际 Service ID 列表、协议、DRM 状态、音视频 codec、是否确认首帧。未验证字段用 null，不能凭文件名填写实际 Service ID 或音频编码。

## 3. 获取及编译 libatsc3

### 3.1 源码选择与版本固定

首选 [kansonkong/libatsc3](https://github.com/kansonkong/libatsc3)，备选 [jensk-dk/libatsc3_2](https://github.com/jensk-dk/libatsc3_2)。两者 README 可访问，原作者仓库当前访问情况不确定。先固定 fork 的实际 commit，不混用两份源码。

```bash
cd "$WORK/third_party"
git clone https://github.com/kansonkong/libatsc3.git
cd libatsc3
git rev-parse HEAD | tee "$WORK/logs/libatsc3-revision.txt"
git submodule status | tee "$WORK/logs/submodule-status.txt"
cat .gitmodules
# 先审查各 URL，只初始化实际构建需要的公开子模块：
# GIT_TERMINAL_PROMPT=0 git submodule update --init -- <已确认公开的路径>
```

禁止盲目递归克隆所有私有 PHY 模块、输入 GitHub 密码或为 POC 修改真实 Tuner 驱动。若公共依赖无法获取，记录缺失项；只在确认对应目标不使用它们时剥离依赖。记录所有第三方 commit、编译器版本与 patch。

### 3.2 上游构建脚本的已知风险

实际入口为 `src/build_linux.sh`，README 也提及 `src` 下 `make all`。已查阅 fork 的脚本，它会安装依赖、在系统 `/usr/include` 创建 `xlocale.h` 链接、构建自带的旧 libmicrohttpd、Bento4、OpenSSL、SRT，再进行完整 make。**不要直接在有 ROCm 等重要环境的主服务器上原样执行该脚本。** 它还会移动或删除部分源码树内的构建目录，并且未固定 Bento4 revision。

优先在干净 Ubuntu 22.04 VM 或容器内运行原版参考构建；有图形窗口和 veth 的联调使用 VM/宿主的隔离网段更方便。原版脚本仅作为依赖和构建顺序参考，保留日志，不通过升级或替换宿主系统 OpenSSL 修复编译。

```bash
cd "$WORK/third_party/libatsc3"
sed -n '1,220p' src/build_linux.sh
sed -n '1,160p' linux-build-deps
find src -iname '*makefile*' -o -iname '*cmakelists*'
rg -n 'atsc3_listener_metrics_ncurses_httpd_isobmff|atsc3_mmt_listener_to_http_hls_fmp4|libap4|microhttpd' src --glob '*[Mm]akefile*'
find . -iname '*run_atsc3_listener_metrics_ncurses*'
```

在隔离环境、审查脚本及准备公开依赖后，可从 `src` 运行 `bash build_linux.sh`，但它不是已在 22.04 验证的命令。更推荐 Agent 从 Makefile 找到具体 demo target，逐项构建必需依赖。Bento4 的官方仓库为 [axiomatic-systems/Bento4](https://github.com/axiomatic-systems/Bento4)，依照 Makefile 预期的头文件、静态库位置构建；选择兼容 commit 后固定，不默认 HEAD 一定兼容。

若 `xlocale.h` 不存在，优先修改受影响源码或在工程局部 `compat/` 提供兼容头并设置 `-I`，不要改系统头文件。若 SRT / OpenSSL / USB vendor PHY 只是其他目标依赖，先尝试仅编译播放 demo；禁止删除实际使用的协议功能以换取编译通过。每个补丁必须说明原因。

### 3.3 构建验收 Gate B

- [ ] 保存 fork URL、commit、子模块版本、GCC/CMake/FFmpeg 版本。
- [ ] 找到并实际编译 `atsc3_listener_metrics_ncurses_httpd_isobmff`，确认 `file` 和 `ldd` 无缺失依赖。
- [ ] 找到 wrapper 的实际路径，检查 FFplay pipe/HTTP 输出方式及参数。
- [ ] 另行定位 `atsc3_mmt_listener_to_http_hls_fmp4`（若可构建，保留作为 MMT 备用参考）。
- [ ] 记录构建命令及全部错误，确保新环境可复现。

**时间盒：6–12 小时。** 若仍未成功，先试备选 fork 或较旧的隔离工具链；不要同时开发 GUI。无法编译不是 POC 通过。

## 4. POC 01A：跑通现有播放器（Reference Baseline）

### 4.1 创建独立虚拟网卡

`tcpreplay` 回放真实 multicast Ethernet 帧，不能向家庭实际网卡发送；使用独立 veth 对，两个端均保持在测试环境，不接入 bridge。下面适用于已经确认是 Ethernet PCAP 的样本。

```bash
sudo ip link add a3tx type veth peer name a3rx
sudo ip link set a3tx up
sudo ip link set a3rx up
sudo ip link set a3rx promisc on
ip -br link show a3tx
ip -br link show a3rx
# 完成测试、终止进程后清理：sudo ip link del a3tx
```

如果接口已经存在，先确认确由本项目创建，不能删除其它应用的接口。若 libpcap 报权限不足，可在隔离 VM 中给测试进程受控抓包权限（例如 `cap_net_raw`，必要时 `cap_net_admin`），不要以 root 运行整个桌面播放器。下面 tcpdump/tcpreplay 使用 sudo。

### 4.2 三个终端的操作

终端 A（可选）：`sudo tcpdump -ni a3rx -c 20 udp` 验证回放确实到达接收端。

终端 B：根据上一节找到 wrapper，进入它所要求的目录，检查脚本后按 README 方式启动：

```bash
# 这是上游 README 的调用方式；实际工作目录以 find 结果和 wrapper 内容为准。
./run_atsc3_listener_metrics_ncurses a3rx
```

若 wrapper 不存在，直接运行实际编译出的 demo 并根据源码确认 FFplay/FIFO 启动方式；不要凭空假设参数。必须保留 ncurses 的可交互终端，不能直接把 stdout 重定向破坏 UI；可用 `script` 记录终端或单独保存 debug 输出。

终端 C（先 ROUTE）：

```bash
sudo tcpreplay --intf1=a3tx --loop=1 "$WORK/samples/T_ROUTE.pcap"
# ROUTE 验证结束后停止 demo 并清空本次独立缓存，再启动 demo，测试 MMT：
# sudo tcpreplay --intf1=a3tx --loop=1 "$WORK/samples/20180405_tr_mmt_60s.pcap"
```

默认按 capture 时间发送，首测不要用 `--topspeed`。在 ncurses UI 中按 README：`r` 选择 ROUTE，`m` 选择 MMT，`s` 选择 Service ID，必要时 `v` 和 `a` 指定 video/audio TSI 或 packet_id。实际 ID 必须从 SLT、SLS、MPT 等观察结果取得。若文件太短，先完成节目发现，再重新启动会话回放一次；不要默认无限循环（时间戳会回跳）。

验证 FFplay 显示 HEVC 视频、至少持续 10 秒；记录首帧时间、流 ID、片段生成数量、FFplay 错误。如果无声但视频正常，记录音频解码错误，不判协议失败。若无图形环境，可以保存 demo 的重组输出供 `ffprobe` / FFmpeg 解码；仍需一次实际图形播放验证才能声称 UI 播放通过。

### 4.3 故障隔离

| 现象 | 检查顺序 |
|---|---|
| tcpdump 无包 | PCAP 链路类型、veth 状态、回放接口、权限 |
| UDP 有包但无 SLT | LLS multicast、LLS 压缩/签名、是否是 STLTP、样本是否缺失 SLT |
| SLT 有但无媒体 | Service 选择、SLS bootstrap IP/port、MMT MPT 或 ROUTE S-TSID/MPD |
| 有媒体无画面 | init segment、关键帧、Track ID、moof/trun offset、是否加密、codec |
| 只有画面没有声音 | AC-4/MPEG-H 支持、音轨选择、时间戳；不先改协议栈 |
| 播放卡顿 | 捕获丢包、对象未完成、时间戳回跳、缓冲欠载、播放器日志 |

若 GPAC 样本不适配当前 fork，允许更换已确认的非 DRM 测试文件，记录原因。ROUTE 可用 [GPAC ROUTE 文档](https://wiki.gpac.io/Howtos/route/) 作为独立参考，不将 GPAC 的成功冒充 libatsc3 成功。

### Gate A：原版参考播放

- [ ] R01 或替代 ROUTE 样本：发现真实 Service、至少 10 秒连续视频。
- [ ] M01 或替代 MMT 样本：发现真实 Service、至少 10 秒连续视频。
- [ ] 保存两次回放的日志、实际 Service ID、音频状态及截图或解码证据。

两个协议分别通过才进入后续集成；单协议通过只能称部分成功。

## 5. POC 01B：最小独立 CLI

### 5.1 架构

```mermaid
flowchart TD
    F[PCAP file] --> R[Offline PcapReader]
    R --> U[Ethernet IPv4 UDP adapter]
    U --> L[libatsc3 LLS / SLT]
    L --> S[Service Registry]
    S --> C[CLI list / play]
    U --> M[MMTP reassembly]
    U --> D[ROUTE object recovery]
    C --> M
    C --> D
    M --> MF[fMP4 remux or local HLS]
    D --> DF[Local MPD and M4S]
    MF --> P[External ffplay / mpv]
    DF --> P
```

不使用虚拟网卡作为正式 CLI 输入。采用 libpcap offline API 或现有 virtual PHY 回放器，以实际源码签名为准。第一版仅支持已确认的 Ethernet / IPv4 / UDP；VLAN、raw IP、IPv6、IP fragmentation、ALP、STLTP 如果未实现必须明确报错或计数，不能静默误解析。

项目接口（以下均为**待实现**，并非 libatsc3 自带命令）：

```bash
./build/atsc3-cli list samples/T_ROUTE.pcap --json
./build/atsc3-cli list samples/20180405_tr_mmt_60s.pcap --json
./build/atsc3-cli play samples/T_ROUTE.pcap --service <实际ID>
./build/atsc3-cli play samples/20180405_tr_mmt_60s.pcap --service <实际ID>
./build/atsc3-cli extract samples/T_ROUTE.pcap --service <实际ID> --out artifacts/route
```

CLI `list` 输出真实 Service ID、BSID（可得时）、major/minor、shortServiceName、SLS 协议、目标 IP/port、可选 source IP；缺失字段为 null，日志走 stderr，stdout 只输出 JSON。SLT 的 slsProtocol 用于发现 SLS，媒体组成必须再依 SLS/MPT/S-TSID 判定，不能简单认定整个 Service 永远只有一种协议。

示例数据结构（值是虚构示例，不是测试流预期答案）：

```json
{
  "services": [{"bsid": 100, "serviceId": 4097, "major": 7, "minor": 1,
    "name": "Test", "slsProtocol": "ROUTE", "destinationIp": "239.1.1.1",
    "destinationPort": 5000, "sourceIp": null}],
  "scanComplete": false
}
```

`list` 默认快速扫描捕获时间前 10 秒（不足则读到 EOF），可提供 `--scan-seconds` 和 `--full-scan`。如无 SLT 扩大窗口；始终注明扫描范围与是否读到 EOF。Service 按 BSID + serviceId 去重，保留更新。对于所选 Service，`play` 从文件头重新初始化解析会话，避免丢掉信令及 init segment。

### 5.2 源码定位任务（先找代码，不编造 API）

```bash
cd "$WORK/third_party/libatsc3"
rg -l 'pcap_open_offline|atsc3_pcap_replay' src
rg -l 'slt_table_present|lls_slt_monitor|atsc3_lls_slt' src
rg -l 'mfu_context|mpu_sequence_number|MMTHSample' src
rg -l 'route_object|sls_alc|s_tsid|content_location' src
rg -l 'isobmff|libap4|hls_fmp4' src
```

输出 `docs/upstream-map.md`，列出真实文件、函数、参数、内存 ownership、回调注册方式、线程模型和已有测试。不要把本文的架构名当作 libatsc3 的真实 API。优先复用上游成熟重组路径，最小化 patch，隔离上游与本项目代码。

### 5.3 ROUTE 路径（优先实现）

1. SLT bootstrap → USBD/S-TSID/MPD → 建立 session/TSI/TOI 映射。
2. 复用 libatsc3 LCT 对象恢复；只发布完整且验证过的对象，不能把部分写入文件暴露给播放器。
3. 缓存 init 与 m4s，遵循 content-location 和 MPD 的 segment timeline；不要把 TOI 简单当文件名或 PTS。
4. 第一版可复用上游 remux/pipe 输出；若使用 DASH，提供仅监听 `127.0.0.1` 的本地 HTTP 服务，正确处理 MPD 的历史 wall-clock（动态 MPD 需重建相对回放时间或生成可用本地 manifest），保留原始媒体时间轴。
5. 外部 mpv/FFplay 播放，观察首帧是否在 PCAP 尚未读完时产生。

### 5.4 MMT 路径

1. SLT bootstrap → MMT signaling/MPT → asset 和 packet_id 映射。
2. 复用现有 MPU/MFU 重组，对乱序、缺片、不同 Track 的时间信息进行处理。
3. 保留各 Track init、moof/mdat、MPU sequence、decode/presentation time；使用原 demo 的 Bento4 remux 或 HLS fMP4 输出作为起点。
4. 输出符合 ISO BMFF 的连续流或本地 HLS。若音视频来自独立 init/fragment，不允许直接把两套 MP4 box 交错拼接；需要合法多 Track remux 或分别提供轨道 manifest。
5. 首轮优先视频，保留音频信息；不自行实现 AC-4/MPEG-H 解码器。

### 5.5 媒体输出和验证

优先用可观测的媒体输出：临时目录中保留 init 和首批 fragment，或保存上游已 remux 的完整短样本。生产者与消费者独立运行，使用有界队列；当缓存超限时阻塞文件读取，而不是无限制解析整文件。默认按 PCAP capture 相对时间回放，允许短时间预缓冲（目标 2–5 秒）；媒体 PTS/DTS 不直接使用抓包时间。

如果实际得到的是单 Track、同一 init 对应且时间轴连续的 fMP4，可以用 `cat` 做短样本诊断：

```bash
# 以下文件名为本项目约定，必须先确认真实输出与顺序。
cat init.mp4 seg0001.m4s seg0002.m4s > probe.mp4
ffprobe -v error -show_streams -show_format -of json probe.mp4
ffmpeg -v error -i probe.mp4 -map 0:v:0 -an -f null -
ffplay -autoexit probe.mp4
```

这不是通用合并算法。真正播放时不要每收到一个片段就重启播放器。可采用单路 pipe（`ffplay -i pipe:0`）、本地 DASH 或 HLS；若上游已经提供有效播放路径，避免同时重写三种。HTTP 仅 loopback，限制对象路径、防止 `../` 穿越，临时文件不覆盖源文件。

### 5.6 最小代码结构

```text
atsc3-player/
  CMakeLists.txt
  README.md
  docs/                    # upstream-map、测试报告、决策记录
  third_party/libatsc3/    # 固定 commit，补丁另存
  patches/
  src/
    cli/
    input/PcapReader.*
    atsc3/LibAtsc3Adapter.*
    atsc3/ServiceRegistry.*
    playback/PlaybackSession.*
    playback/RouteOutput.*
    playback/MmtOutput.*
  tests/
  scripts/
  samples/                 # PCAP 不提交，仅 manifest 和校验值
  artifacts/               # 解封装媒体不提交
  logs/                    # 原始日志不提交，报告可提交
```

线程建议：一个读取/协议 worker 串行调用 libatsc3，输出队列交给独立播放器或 HTTP worker；尚未确认 libatsc3 线程安全前，不并行操作同一 context。每次选择节目创建独立 session，stop 时通知 worker、关闭 queue/pipe、结束播放器子进程、join、释放 native context。处理 EOF、Ctrl+C、解析失败及无选中 Service；禁止复用已释放回调内存。切台和 seek 后续做，但第一版至少支持退出后重新选择另一 Service。

## 6. 测试与验收（Definition of Done）

| 编号 | 测试 | 通过条件 | 证据 |
|---|---|---|---|
| T01 | 构建 | 干净环境可重复编译 | build log + commits |
| T02 | ROUTE discovery | 实际 SLT 与 CLI JSON 一致 | SLT dump + JSON |
| T03 | MMT discovery | 同上，真实 Service ID | SLT dump + JSON |
| T04 | ROUTE playback | 自动选台后，至少 10 秒连续视频，源文件尚未处理到 EOF 时产生首帧 | player log/截图、capture read offset |
| T05 | MMT playback | 同上 | player log/截图、capture read offset |
| T06 | 媒体合法性 | 两协议各有可供 ffprobe 识别的短样本，FFmpeg 成功解码视频 | JSON + decode log |
| T07 | 多节目 | X01 若实际含多节目，CLI 列表与 SLT 一致；否则换样本 | list.json + 选台日志 |
| T08 | 错误文件/不存在 Service | 清晰错误、非零退出，无 crash | stderr + exit code |
| T09 | 停止与重启 | 连续 3 次打开/停止/重新打开，无卡死和残留播放器 | 日志、进程检查 |
| T10 | 音频 | 能识别音频类型；可用 codec 则出声，不可用则明确报告 | ffprobe + 音频状态 |

T01–T09 为 POC 01 核心验收，T10 中音频真实输出为加分项。若样本无法提供完整 10 秒视频，必须换样本或标记未通过，不降低门槛以宣称通过。首帧延迟、峰值 RSS、丢包/残缺对象数须实测记录；首帧目标 5–15 秒（依捕获起点、SLT 和关键帧周期变化），不是硬性保证。建议后续用 ASan/UBSan 测试损坏 PCAP，解析器必须做长度边界检查。

每个用例报告：`PASS / FAIL / BLOCKED / NOT RUN`，实际命令、commit、样本 SHA-256、观测、耗时、日志路径。禁止生成虚构成功日志、截图或测试结果。所有未测试项保留 NOT RUN。

## 7. 里程碑及业余开发估算

| 里程碑 | 工作内容 | 有效开发时间（估算） |
|---|---|---:|
| M0 | 下载、检查两个样本、环境准备 | 1–3 h |
| M1 / Gate B | 编译、固定依赖、原版工具 | 4–12 h |
| M2 / POC 01A | veth 回放、双协议原版播放 | 3–8 h |
| M3 / POC 01B | offline reader、Service Registry、CLI list | 4–8 h |
| M4 | ROUTE、MMT 输出适配、外部播放器 | 8–18 h |
| M5 | 测试、清理、可重复运行文档 | 3–6 h |
| **POC 01 合计** | **无 GUI，双协议实际可播放** | **23–55 h** |
| POC 02 | Qt 拖拽、Service list、外部播放器切台 | 8–16 h |
| POC 03 | libmpv 嵌入、播放控制、会话生命周期 | 12–24 h |
| POC 04 | 音频、格式扩展、Seek 索引、兼容性 | 30–80 h 或更多 |

第一个周末优先完成 M0–M2；完整 POC 01 按每天 2–3 小时约 2–4 周（包含非每日开发及调试弹性，实际按阻塞情况调整）。如参考 demo 能直接构建且样本适配，进度会明显加快。此前的快速估计只适合理想条件；本计划将可复现 CLI 和双协议真实验收计入工作量。任何阶段遇到公开依赖缺失、旧标准差异或 DRM 样本，工期可能超过上界。

### 后续产品设计边界

- POC 02：Qt `dropEvent` 获取文件路径，调用 Backend list，逐步刷新 Service 列表；选中后启动独立 play session；不把整个 PCAP 载入 GUI 内存。
- POC 03：通过 libmpv API 集成视频表面、暂停/音量；暂停时限制生产者缓存，换台清空队列并重建会话。
- POC 04：基于 PCAP offset + signaling/init + random access point + 时间戳建立 Seek Index；不以 PCAP byte offset 直接冒充时间位置。增加 PCAPNG、raw ALP、STLTP 输入适配。AC-4/MPEG-H 使用合法可用的解码实现并评估分发条件。

## 8. 直接交给 Coding Agent 的启动指令

```text
你负责 ATSC 3.0 File Player 项目的 POC 01。阅读本开发计划。
本轮仅执行 M0–M2：准备两个真实 PCAP，确认文件封装和 UDP/LLS，
固定 kansonkong/libatsc3 的实际 commit，审查 Makefile/构建脚本，
在隔离环境中构建现有 ncurses + ffplay 播放 demo，分别验证 ROUTE 和 MMT。
不要先做 Qt、不要从零实现协议栈、不要修改宿主系统头文件或 GPU 驱动。
不要克隆需要凭据的私有模块；缺失依赖记录为 blocker。
从实际源码确定函数名、构建目标和运行参数，不编造 API。
每个关键命令保留日志，记录样本来源、SHA256、Service ID 和媒体实际结果。
如果没有 GUI，用 ffprobe/ffmpeg 解码作为阶段证据，注明尚未完成图形播放。
提交 docs/upstream-map.md、docs/poc01a-report.md、可复现脚本及最小补丁。
报告 PASS/FAIL/BLOCKED/NOT RUN，不得伪造测试数据。完成 Gate A 后再开始 M3。
```

建议单独开启第二个 Agent task 处理 M3–M5，输入上游映射、固定 revision、实际样本 JSON 和 Gate A 报告。这样可以避免上下文过长、重复编译及无依据重写代码。

## 9. 参考资料与核实记录

以下链接查阅日期为 2026-12-03；公开网页可读不等于大型文件已下载成功。

1. [libatsc3 首选 fork README](https://github.com/kansonkong/libatsc3) — 双协议 demo、构建入口、ncurses 操作、旧版实现限制。
2. [libatsc3 备选 fork](https://github.com/jensk-dk/libatsc3_2) — 可读备用源码及说明。
3. [首选 fork build_linux.sh](https://github.com/kansonkong/libatsc3/blob/master/src/build_linux.sh) — 已阅读脚本，确认旧依赖、系统链接、完整构建等风险。
4. [GPAC PCAP 目录](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/) 与 [MMT 子目录](https://download.tsi.telecom-paristech.fr/gpac/tests/atsc_pcap/mmt/) — 已确认文件名、近似大小和日期；未下载实测。
5. [Airwavz 测试流索引](https://redzonereceiver.tv/captures) — 补充数据源；原始 MMT/ROUTE GitHub 仓库本次无法访问。
6. [ATSC A/331 标准主页](https://www.atsc.org/atsc-documents/3312017-signaling-delivery-synchronization-error-protection/) 与 [ATSC 3.0 标准列表](https://www.atsc.org/atsc-documents/type/3-0-standards/) — 信令、交付与同步的规范入口；需兼顾老 capture 对应版本。
7. [Bento4](https://github.com/axiomatic-systems/Bento4)、[FFmpeg](https://ffmpeg.org/)、[mpv](https://github.com/mpv-player/mpv)、[GPAC](https://github.com/gpac/gpac)。
8. [libatsc3 Wireshark dissector](https://github.com/jjustman/wireshark-atsc3.git) — 上游 README 所列参考，本次未验证构建。

发布前审计 libatsc3、Bento4、FFmpeg、mpv、Qt 和所有依赖的实际 LICENSE、构建选项与链接关系，不能假定独立进程就自动解决授权问题。此计划只针对个人本地 POC，不构成商业发行授权或专利判断。
