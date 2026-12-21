# ESP32 网络收音机 · WAV HTTP 优先播放

本项目基于 ESP32 双核开发板、W5500 有线网卡和 I2S DAC 实现互联网电台。支持通过网页管理电台和网络，也可接收已经由上游 AirPlay 推送端转换成 PCM WAV 的 HTTP 音频流。外部音频播放具有优先级，连接结束后自动恢复当前选中的电台。

项目采用无 PSRAM 配置，针对 ESP32-audioI2S 3.2.1 修复了 AAC 解码内存分配、HLS 分片衔接、MPEG-TS 接收及多核音源切换等问题。

## 1. 主要功能

- W5500 有线网络优先，网络故障时自动切换到 Wi-Fi。
- 支持普通 HTTP MP3、AAC、HLS（M3U8，包含 AAC 及 MPEG-TS 音频分片）等电台流。
- 支持 DHCP、静态 IPv4、子网掩码、网关、DNS 和 Wi-Fi 凭据配置。
- 内置四个电台，最多可保存十个电台，支持添加、播放、编辑和删除。
- 网页采用宽屏三栏布局，显示网络配置、电台配置、AirPlay 配置，窄屏自动调整布局。
- 支持短按 BOOT 键切换电台。
- HTTP WAV 服务端口可配置，默认 8080，支持 POST、PUT 和 Chunked 实时传输。
- 正常广播和外部 WAV 共用音频缓冲区、音频输出任务和 I2S 驱动。
- 设置及选中的电台保存到 NVS，断电重启后恢复。
- 串口输出播放状态、网络错误和 WAV HTTP 接收事件。

## 2. 硬件及引脚

当前编译目标为经典 ESP32（例如 ESP32-D0WDQ6 / ESP32-WROOM-32，双核），4 MiB Flash，禁用 PSRAM。

### W5500 SPI 有线网卡

| W5500 信号 | ESP32 GPIO |
|---|---:|
| SCK | 18 |
| MISO | 19 |
| MOSI | 17 |
| CS | 5 |
| INT | 16 |
| RST | 4 |

### I2S 音频输出

| I2S DAC 信号 | ESP32 GPIO |
|---|---:|
| BCLK / BCK | 12 |
| LRCK / LRC / WS | 27 |
| DIN | 14 |

W5500 和 I2S DAC 的供电及逻辑电平按实际模块要求接线，所有设备共地。

GPIO2 为状态 LED，GPIO0 为 BOOT 按钮。短按 BOOT 可切换到下一台电台。

引脚定义位于 [esp32_radio.ino](esp32_radio.ino) 顶部。

## 3. 项目文件

| 文件 | 作用 |
|---|---|
| `esp32_radio.ino` | 主程序，管理 W5500、Wi-Fi、网页、NVS、电台、广播接收任务和 WAV HTTP 服务。 |
| `wav_http.h` | 外部音频的协议解析器，解析 HTTP 请求、检查 `/airplay` 路径、解包 Chunked 请求体、识别 RIFF/WAVE 和 PCM 参数。 |
| `compile.sh` | 构建脚本，自动解压音频库、顺序应用补丁并编译，支持增量构建和清理构建目录。 |
| `arduino_dump` | 输出 Arduino CLI、开发板 Core、已安装工具和库等环境信息。 |
| `ESP32-audioI2S-3.2.1.tar.gz` | 必需的上游音频库源代码压缩包。 |
| `audio-3.2.1-*.patch` | 本项目对音频库的修改，具体见下表。 |
| `build/` | 自动生成的依赖、编译中间文件和最终固件。 |

### 音频库补丁

以下补丁按 `compile.sh` 中的顺序应用。

| 补丁文件 | 用途 |
|---|---|
| `audio-3.2.1-prebuffer.patch` | 为普通网络 MP3 加入预缓冲及缓冲不足后重新积累数据的逻辑。 |
| `audio-3.2.1-http-trace.patch` | 初期 HTTP 调试及响应头处理改进。后续补丁精简了常规 HTTP 详细日志。 |
| `audio-3.2.1-http-peer.patch` | 修复不同 HTTP Host 之间的连接切换，例如 HLS 播放列表与 AAC 分片的域名不同。 |
| `audio-3.2.1-aac-memory.patch` | 修复无 PSRAM AAC 解码的内存分配，缩小并复用解码工作区，增加内存分配失败检查。 |
| `audio-3.2.1-station-buffer.patch` | 支持根据电台类型调整环形缓冲，切台时安全停止解码任务，提供内存失败诊断。 |
| `audio-3.2.1-playback.patch` | 根据 HLS 的 MEDIA-SEQUENCE 选择后续分片，避免重复播放，并修正部分 HLS 缓冲写入逻辑。 |
| `audio-3.2.1-hls-gap.patch` | 刷新 HLS 播放列表时保留正在工作的解码器，减少分片交接时有数据却停止解码的卡顿。 |
| `audio-3.2.1-hls-ts.patch` | 修复 MPEG-TS 接收、Chunked 分块和启动播放阈值，适配无 PSRAM 的较小缓冲区。 |
| `audio-3.2.1-pushed-pcm.patch` | 新增外部 PCM 输入、缓冲写入、独立 PCM 播放及排空接口，支持音源抢占、I2S 参数切换和 DMA 队列清理。 |

`wav_http.h` 和 `audio-3.2.1-pushed-pcm.patch` 均是当前 WAV HTTP 功能所需文件。重新编译时必须保留主程序、构建脚本、源代码压缩包和全部补丁。生成的 `build/` 可以删除后重建。

## 4. 开发环境与编译

当前项目已经使用以下环境完成编译。

| 组件 | 版本或参数 |
|---|---|
| Arduino CLI | 1.6.0 |
| Espressif Arduino Core | esp32:esp32 3.3.13 |
| 音频库 | ESP32-audioI2S 3.2.1 |
| 开发板 FQBN | esp32:esp32:esp32 |
| 分区方案 | huge_app |
| PSRAM | disabled |
| 串口速率 | 115200 |

原项目说明将 ESP32-audioI2S 3.2.1 标记为最后一个无 PSRAM 版本（last release without PSRAM）。当前工程固定使用该版本作为无 PSRAM 方案的基线。需要从上游发布页获取对应源代码压缩包，并将文件命名为 `ESP32-audioI2S-3.2.1.tar.gz`，放在项目根目录。

- [ESP32-audioI2S 3.2.1 上游发布页](https://github.com/schreibfaul1/ESP32-audioI2S/releases/tag/3.2.1)
- [官方 Espressif 开发板索引](https://espressif.github.io/arduino-esp32/package_esp32_index.json)

压缩包内部应包含 `ESP32-audioI2S-3.2.1/` 目录。可以用以下命令检查。

```bash
tar -tzf ESP32-audioI2S-3.2.1.tar.gz | head
```

当前构建脚本使用 `/home/ubuntu/bin/arduino-cli`。在其他主机上，应按照实际安装位置调整脚本中的 CLI 路径。

使用以下命令检查或安装所需开发板 Core。

```bash
arduino-cli version
arduino-cli core list
arduino-cli core install esp32:esp32@3.3.13 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

使用以下命令查看开发板型号及编译选项。

```bash
arduino-cli board listall esp32
arduino-cli board details --fqbn esp32:esp32:esp32
```

更换芯片型号、Flash 大小或 PSRAM 配置时，需要相应调整 FQBN、分区选项及引脚，并重新验证音频库和硬件功能。当前补丁和 AirPlay 入口基于 Arduino ESP32 3.x 的 I2S、ETH 和 Network API。

### 编译项目

在项目根目录执行以下命令。

```bash
cd /home/ubuntu/code/esp32_radio
./compile.sh
```

首次编译会创建 `build/`、解压音频库并应用全部补丁。以后执行同一个命令会复用编译缓存。脚本会根据压缩包及补丁文件的 SHA-256 判断是否需要重新生成依赖源码。

需要彻底清理后重新编译时，执行以下两条命令。

```bash
./compile.sh --clean
./compile.sh
```

`--clean` 只删除构建目录。执行下一条命令才重新生成固件。

使用本项目的环境诊断脚本。

```bash
./arduino_dump
```

也可以直接阅读 `compile.sh` 中的 `arduino-cli compile` 参数。补丁应用顺序和依赖管理以该脚本为准。

## 5. 固件生成与烧录

编译输出位于 `build/`。

| 文件 | 烧录起始地址 | 用途 |
|---|---|---|
| `esp32_radio.ino.bin` | 0x10000 | 应用固件，通常用于升级现有设备。 |
| `esp32_radio.ino.merged.bin` | 0x0000 | 包含 bootloader、分区表、初始化数据及应用的合并镜像，适合新板首次烧录或完整恢复。 |
| `esp32_radio.ino.bootloader.bin` | 0x1000 | Bootloader。 |
| `esp32_radio.ino.partitions.bin` | 0x8000 | 分区表。 |
| `esp32_radio.ino.elf` | — | 带符号的可执行文件，用于调试和解析崩溃地址。 |

当前 `huge_app` 分区方案的主要地址如下。

| 分区 | 起始地址 | 大小 |
|---|---|---:|
| NVS | 0x9000 | 20 KiB |
| OTA 初始化数据 | 0xE000 | 8 KiB |
| 应用 app0 | 0x10000 | 3 MiB |
| SPIFFS | 0x310000 | 896 KiB |
| Core dump | 0x3F0000 | 64 KiB |

已经运行匹配 bootloader 和分区表的设备升级时，使用应用固件写入 0x10000，可保留其他分区内的电台和网络设置。

合并镜像从 0x0000 写入外部 SPI Flash，并会覆盖写入范围内的原有数据。芯片制造时固化的 ROM 启动代码仍然存在。

### Linux 手动烧录

使用当前 Arduino Core 随附的 esptool 5.3.1。根据实际串口设备替换 `/dev/ttyUSB0`。

**应用升级**

```bash
/home/ubuntu/.arduino15/packages/esp32/tools/esptool_py/5.3.1/esptool --chip esp32 --port /dev/ttyUSB0 --baud 460800 write-flash 0x10000 build/esp32_radio.ino.bin
```

**新板完整烧录**

```bash
/home/ubuntu/.arduino15/packages/esp32/tools/esptool_py/5.3.1/esptool --chip esp32 --port /dev/ttyUSB0 --baud 460800 write-flash 0x0 build/esp32_radio.ino.merged.bin
```

### Windows 手动烧录

安装 esptool 后，在固件所在目录执行。根据设备管理器里的实际端口替换 COM3。

```powershell
py -m pip install esptool
py -m esptool --chip esp32 --port COM3 --baud 460800 write-flash 0x10000 esp32_radio.ino.bin
```

**首次完整烧录**

```powershell
py -m esptool --chip esp32 --port COM3 --baud 460800 write-flash 0x0 esp32_radio.ino.merged.bin
```

如果高速烧录通信失败，可将波特率降为 115200。烧录时需要释放串口监视程序占用的串口。

## 6. 网页配置与日常使用

设备开机后优先初始化 W5500。有线或无线网络获得 IP 地址后，串口会打印访问地址。

```text
Radio Web: http://192.168.88.221
WAV HTTP: network ready, endpoint http://192.168.88.221:8080/airplay
```

实际 IP 以设备串口输出为准。用同一局域网内的浏览器打开 Radio Web 地址。

桌面宽屏主页分为三个区域。

| 左侧 | 中间 | 右侧 |
|---|---|---|
| 网络配置 | 电台配置 | AirPlay 配置 |
| 有线、无线、DHCP、静态 IPv4、网关、DNS、Wi-Fi 凭据 | 电台 URL、备注名、播放、编辑、删除 | WAV HTTP 端口、监听状态、推送地址及完整接收协议 |

较窄的网页自动改为两栏或单栏。网络配置和 WAV 服务端口保存后，设备会自动重启并应用新设置。端口 0 表示关闭 WAV 服务，80 用于网页管理。外部推送端必须使用网页配置的实际 WAV 服务端口。

网络模式默认采用 DHCP。切换到静态 IP 时需要填写有效的 IPv4 地址、掩码、同网段网关和 DNS。网页管理端口默认为 80。

设备只使用一条当前活动的网络路径。有线链路或地址丢失时切换至 Wi-Fi。有线网络电台连接失败时，也会探测互联网连通性并决定重试还是切换网络。普通电台重试间隔约为 5 秒。

### 内置电台

| 电台 | 地址 |
|---|---|
| 清晨音悦台 | `http://live.ximalaya.com/radio-first-page-app/live/1011/64.m3u8` |
| AsiaFM 亚洲粤语台 | `http://live.ximalaya.com/radio-first-page-app/live/999/64.m3u8` |
| 河北音樂廣播 | `http://radio.pull.hebtv.com/live/hebyy.m3u8` |
| 北京音樂廣播 | `http://brtv-radiolive.rbc.cn/alive/fm974.m3u8` |

首次使用时默认选择清晨音悦台。已有设备保留 NVS 内保存的电台和选台记录。旧版内置 HTTPS 地址在首次迁移时更新为对应的 HTTP 地址。

电台地址取决于服务商，可能失效、重定向或受到网络环境影响。用户可通过网页修改。

## 7. AirPlay WAV HTTP 接收协议

本节面向外部音频推送端。推送端将 AirPlay 音频转换成 PCM WAV 后，向 ESP32 建立 HTTP 连接，持续发送 WAV 数据。ESP32 负责接收并通过 I2S 播放。

### 服务地址

```text
http://<ESP32_IP>:<服务端口>/airplay
```

例如，ESP32 IP 为 192.168.88.221，WEB 设置的 WAV 服务端口为 666 时，使用以下地址。

```text
http://192.168.88.221:666/airplay
```

默认端口为 8080。唯一接收路径为 `/airplay`，使用 GET 或其他请求路径会被拒绝，返回 HTTP 400。有效方法为 POST 或 PUT。

### 连接生命周期

1. ESP32 正常播放已选中的电台，WAV HTTP 服务独立监听。
2. 推送端开始或者恢复播放时建立 TCP 连接，发送一次 HTTP 请求。
3. ESP32 确认请求方法、路径和 HTTP 请求头合法后，赋予外部 WAV 流优先级，停止电台接收，释放原解码工作区并清理旧 I2S 输出。
4. 推送端发送 WAV 头和连续 PCM 数据，ESP32 解析采样率、声道数和数据格式，配置 I2S 并开始播放。
5. 推送端暂停或停止时发送 Chunked 终结块，然后关闭连接。若 TCP 直接断开、接收超时或格式错误，ESP32 同样结束该会话。
6. ESP32 清理外部音频缓冲并释放优先级，重新打开当前选中的网络电台。HLS 电台恢复播放时需要重新缓冲。
7. 推送端恢复播放时建立新的连接，重新发送 HTTP 请求和 WAV 头。

服务按单个外部音频会话处理。切换时若原广播正处于阻塞式 TCP 建连或 DNS 查询，实际接管时间可能受到该操作超时的影响。

### HTTP 请求头

实时音频推荐 HTTP/1.1 Chunked 请求，示例如下。每行以实际 CRLF（十六进制 0D 0A）结束，头部最后有一个空行。

```http
POST /airplay HTTP/1.1
Host: 192.168.88.221:666
Content-Type: audio/wav
Transfer-Encoding: chunked
Connection: close

```

- 支持 POST、PUT、HTTP/1.1 和 HTTP/1.0。
- Chunked 请求无需 Content-Length，两者同时出现会被拒绝。
- 也支持具有明确 Content-Length 的普通 WAV 上传。
- 请求解析器无需认证头、User-Agent 或 Expect。
- 如果发送端使用 `Expect: 100-continue`，ESP32 会返回 `100 Continue`。
- 持续发送数据时无需等待最终 HTTP 200 响应。
- WAV HTTP 使用普通 HTTP，地址使用 `http://`。

HTTP 头部总长度上限为 4096 字节，请求行及单个头部行使用 512 字节缓冲。接收等待超时约为 5 秒。

### Chunked 请求体

每个块由长度行、数据和 CRLF 顺序组成。

```text
<十六进制字节长度>\r\n
<指定长度的二进制数据>\r\n
```

第一个块可以发送完整的 44 字节 WAV 头，后续块发送 PCM。下面展示该传输过程。

```text
2c\r\n
<44 字节 WAV 头>\r\n
1000\r\n
<4096 字节 PCM 数据>\r\n
... 持续发送 ...
0\r\n\r\n
```

上面的换行及尖括号内容是说明文字。实际发送时使用 CRLF 和对应的二进制字节。`2c` 表示 44 字节，`1000` 表示 4096 字节。

HTTP 分块与 WAV 音频帧边界可以独立划分。解析器按连续字节流读取 WAV 头，支持 WAV 头跨多个 HTTP chunk，并使用有限大小的缓冲边收边播。

### WAV 音频格式

| 参数 | 支持值 |
|---|---|
| 容器 | RIFF/WAVE |
| AudioFormat | 1（PCM） |
| 采样率 | 8000～48000 Hz |
| 声道 | 1（Mono）或 2（Stereo） |
| BitsPerSample | 16 |
| 数据字节序 | 小端，signed 16-bit PCM |
| 双声道排列 | L、R、L、R…… |
| BlockAlign | 声道数 × 2 |
| ByteRate | 采样率 × 声道数 × 2 |
| data 长度 | 实际长度，或实时流的 0xFFFFFFFF |

44.1 kHz / 双声道 / 16 位 PCM，每秒输入 176400 字节，即 1411.2 kb/s。

**标准 44 字节 RIFF/WAVE 实时流头部示例**

| 偏移 | 长度 | 字段 | 值 |
|---|---:|---|---|
| 0 | 4 | ChunkID | RIFF |
| 4 | 4 | ChunkSize | 0xFFFFFFFF |
| 8 | 4 | Format | WAVE |
| 12 | 4 | Subchunk1ID | fmt（末尾一个空格） |
| 16 | 4 | Subchunk1Size | 16 |
| 20 | 2 | AudioFormat | 1 |
| 22 | 2 | NumChannels | 2 |
| 24 | 4 | SampleRate | 44100 |
| 28 | 4 | ByteRate | 176400 |
| 32 | 2 | BlockAlign | 4 |
| 34 | 2 | BitsPerSample | 16 |
| 36 | 4 | Subchunk2ID | data |
| 40 | 4 | Subchunk2Size | 0xFFFFFFFF |

所有数值字段使用小端序。完整头部的十六进制如下。

```text
52 49 46 46 FF FF FF FF 57 41 56 45 66 6D 74 20
10 00 00 00 01 00 02 00 44 AC 00 00 10 B1 02 00
04 00 10 00 64 61 74 61 FF FF FF FF
```

发送端可以将 RIFF ChunkSize 和 data SubchunkSize 设置为 0xFFFFFFFF，表示实时未知长度。普通文件上传则可填写实际长度。支持在 data 块前跳过常见的 WAV 元数据块，元数据解析有约 64 KiB 的范围限制。

### 使用 FFmpeg 推送测试

使用以下命令推送本地音频文件。

```bash
ffmpeg -re -i input.wav \
  -c:a pcm_s16le -ar 44100 -ac 2 \
  -f wav -method POST -content_type audio/wav -chunked_post 1 \
  http://192.168.88.221:666/airplay
```

`-re` 控制发送速率接近实时。如果需要循环播放，在 `-i` 之前加 `-stream_loop -1`。

也可以测试已知长度的标准 PCM WAV 文件。

```bash
curl --request POST --header 'Content-Type: audio/wav' \
  --data-binary @input.wav http://192.168.88.221:666/airplay
```

请将示例中的 IP、端口和文件名替换为实际值。

### HTTP 响应及断开原因

| 响应 | 意义 |
|---|---|
| 100 Continue | 在收到有效 Expect 请求头时允许继续上传。 |
| 200 OK | 正常上传结束，PCM 排空后且连接仍保持时返回。 |
| 400 Bad Request | 请求方法、路径、头部或 WAV 格式检查失败。 |
| 503 Service Unavailable | PCM 播放初始化失败。 |
| 500 Internal Server Error | 正常上传结束后 PCM 排空未完成。 |

传输期间如果发生连接断开、HTTP body 接收超时、Chunked 格式错误或 PCM 写入超时，服务结束该音频会话，恢复广播。串口打印具体关闭原因。

### WAV HTTP 串口事件

WAV HTTP 采用事件日志。在启动、网络变化、监听成功或失败、连接接入、请求解析、播放、断开时输出相关信息。

**日志示例**

```text
BOOT: WAV HTTP event diagnostics, configured port=666 (enabled)
WAV HTTP: worker started, waiting for network, port=666
WAV HTTP: network ready, endpoint http://192.168.88.221:666/airplay
WAV HTTP: listening on 192.168.88.221:666 (POST/PUT /airplay)
WAV HTTP: connection from 192.168.88.100:54321
WAV HTTP: POST /airplay (chunked)
WAV HTTP: claiming audio output
WAV HTTP: radio stopped, waiting for WAV header
WAV HTTP: header accepted, rate=44100 Hz, channels=2, data_size=4294967295
WAV: playing 44100 Hz, 2 channel(s), 16-bit PCM
WAV HTTP: closing connection, reason=HTTP body complete, pcm_queued=176400 B, peer=disconnected
WAV: ended; resuming radio
WAV HTTP: connection closed, listener ready on port 666
```

以上为格式示例，IP、端口、字节数和关闭原因取决于实际会话。`pcm_queued` 表示本次会话写入音频缓冲区的 PCM 字节数。

## 8. 双核任务和音频内存

### 任务分配

| 核心 | 任务入口 | 主要工作 |
|---|---|---|
| Core 0 | `receiveAudio()`，由 `setup()` 创建 Radio RX 任务 | 打开电台、HTTP/TCP 读取、HLS 播放列表与 AAC/TS 分片接收、压缩数据写入环形缓冲。 |
| Core 0 | `serveWav()`、`playWavRequest()` | WAV HTTP 监听、请求及 WAV 头解析、音源抢占、PCM 写入缓冲。 |
| Core 1 | 音频库 `Audio::taskWrapper()` → `audioTask()` → `performAudioTask()` → `playAudioData()` | MP3/AAC 解码，或直接从 PCM 缓冲读取音频，通过 `playChunk()` 输出至 I2S。 |
| Core 1 | Arduino `loop()` | WEB 管理、按键、网络切换、电台断线重连、串口状态统计及看门狗。 |

Radio RX 创建时配置 8192 字节任务栈，WAV HTTP 任务配置 6144 字节任务栈。两个核心共享可用片内内存。

音源切换由接收任务互斥锁、音频任务互斥锁、`wavPriority` 和音源变更序号协调。外部 PCM 输入使用音频库补丁提供的 `beginPushedPcm()`、`pushPcm()`、`finishPushedPcm()`、`pushedPcmDrained()`。

### 缓冲区

在当前无 PSRAM 构建下，普通 MP3 等链接和明确的 AAC/HLS 链接按不同容量配置压缩音频环形缓冲。

| 链接类型 | 分配容量 | 可用容量 |
|---|---:|---:|
| `.m3u8`、`.aac`、`.aacp`、`.m4a` | 24 KiB | 20480 B |
| 普通 MP3 及其他未匹配上述后缀的链接 | 48 KiB | 45056 B |

音频库保留 4 KiB 用于连续解码读取。URL 类型识别会忽略查询参数和片段。

普通 MP3 在开播和缓冲不足后采用预缓冲。MPEG-TS 在无 PSRAM 的小缓冲区上按容量的四分之三设置启动门槛，并处理短分片结束情况。HLS AAC/TS 根据播放列表顺序接收分片。

WAV 优先播放时优先复用已经分配好的环形缓冲区并以 PCM 字节流填充，开播预缓冲约 40 ms。I2S 实际队列及网络调度也会影响延迟。

20 KiB 音频数据理论上可覆盖以下播放时长。

| 音频格式 | 码率或字节速率 | 缓冲时间 |
|---|---:|---:|
| MP3/AAC 64 kb/s | 8000 B/s | 2.56 秒 |
| MP3/AAC 128 kb/s | 16000 B/s | 1.28 秒 |
| WAV 44.1 kHz 双声道 16 bit | 176400 B/s | 约 116 ms |
| WAV 48 kHz 双声道 16 bit | 192000 B/s | 约 107 ms |

这些是按完整缓存容量计算的理论值，运行时的可用播放余量会受最低帧长度、DMA 队列、数据到达速率和当前缓冲量影响。

ESP32 无 PSRAM 时仍需要为网络协议栈、AAC 工作区、FreeRTOS 任务和 I2S DMA 保留片内存。HTTPS/TLS 握手会占用额外 RAM，某些 HTTPS 电台可能因片内连续内存不足而无法播放。四个预设台当前使用 HTTP 地址。

## 9. 串口播放统计与故障诊断

普通广播期间约每秒输出一次播放状态，每条统计使用单个 LF 换行。

```text
Radio [W5500]: buffer=20480/20480 B, pcm=22528 frames/1000 ms, chunk_waits=0, idle=10 ms
```

| 字段 | 含义 |
|---|---|
| buffer | 当前压缩音频缓冲量 / 最大可用容量，单位字节。 |
| pcm | 统计时间内通过 PCM 输出回调记录的音频帧数，每帧包含所有声道的一个采样时刻。 |
| chunk_waits | 特定 HTTP Chunked 分块等待事件计数。 |
| idle | 自主循环最后一次观察到 PCM 帧数增长以来的时间，单位毫秒。 |

例如 22050 Hz 的电台稳定播放时，每秒通常会产生约 22050 个 PCM 帧。48000 Hz 电台则约为 48000 个 PCM 帧。日志统计受帧边界、采样时刻和实际时间间隔影响。

如果 buffer 大幅下降后 PCM 输出减少，可能是网络供流或 HLS 分片交接出现空窗。如果 buffer 仍接近满格却长时间没有 PCM 输出，还需要检查解码任务和 I2S 输出进度。单次 idle 值不能直接代表扬声器实际卡顿的时长，PCM 输出回调位于 I2S 写入前。

### AAC 内存不足

出现内存分配失败时，串口可能输出以下信息。

```text
AAC decode error -34 : AAC decoder out of memory
AAC allocation failed at ..., requested=... B, free_internal=... B, largest_internal=... B
```

`free_internal` 是片内可用堆总量，`largest_internal` 是最大的连续片内空闲块。解码时申请的单个工作区需要有足够大的连续内存。优先检查实际电台协议、输入缓冲配置、HTTPS/TLS 开销和失败分配位置。

### 电台返回 404 或播放失败

检查网页中的完整电台 URL、域名、文件路径及必要查询参数。串口中的 `info HTTP request failed: HTTP/1.1 404 Not Found` 是设备请求网络电台时收到的服务器错误。

### WAV 推送无法连接或收到 HTTP 400

先查看网页上 WAV 服务端口和监听状态，再核对串口中实际打印的监听地址。

- 如果存在 `listen failed`，检查端口是否已被占用、网络是否上线，结合 errno 和错误描述定位。
- 如果有监听成功日志但完全没有 `connection from`，核对发送端目标 IP、端口、网络可达性以及是否烧录了当前固件。
- 返回 `expected /airplay` 时，确认发送端使用 `/airplay` 路径。
- 返回 `invalid or unsupported PCM WAV header` 时，核对 PCM 16 位、采样率、声道数、WAV header 和小端序。
- 连接后主动关闭时，查看 `closing connection, reason=...` 和 `pcm_queued`。接收超时、Chunked CRLF 错误、网络离线和缓冲写入超时会结束会话。

### 关闭串口时 ESP32 重启

某些 USB-UART 转接芯片和串口监视软件会在关闭串口时改变 DTR/RTS 信号，可能触发开发板的自动复位电路。检查串口软件的 DTR、RTS 和硬件流控设置。Linux 下可使用以下命令关闭 HUPCL。

```bash
stty -F /dev/ttyUSB0 -hupcl
```

[Espressif 官方 ESP32 自动复位与 Boot Mode Selection 说明](https://docs.espressif.com/projects/esptool/en/latest/esp32/advanced-topics/boot-mode-selection.html)。

## 10. 维护与版本管理

- 主程序、`wav_http.h`、`compile.sh`、全部音频库补丁和本说明均属于项目源码。
- 音频库源代码压缩包是构建依赖，需要随项目提供或能够按指定版本重新获取。
- `build/` 为生成内容，通常不纳入源码版本管理。需要修改音频库时，应修改对应补丁，确保清理构建目录后仍能复现全部修改。
- 升级 Arduino Core、音频库版本或开发板型号后，需要重新验证补丁、串口、网络、HLS 播放和 WAV 抢占流程。
- 烧录新版本后，建议依次验证四个电台、网页配置保存、WAV 推送、推送端暂停/停止恢复广播及重复连接。

上游 ESP32-audioI2S 的许可证和版权声明位于其源代码压缩包内，使用和分发该库及相关修改时应遵循该许可证。
