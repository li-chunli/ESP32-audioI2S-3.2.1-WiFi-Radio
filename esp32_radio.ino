//
//
//需要 临时 token https://tingfm.com/radio/153
//
//
//
//怀集音乐之声
//https://ytcast.radio.cn/82/radios/22518/index_22518.m3u8?type=1&key=4350582c0ac1237eb234dd4a826cb0dd&time=6b16617c
//
//上海动感101
//https://ytcast.radio.cn/64/radios/21311/index_21311.m3u8?type=1&key=5e8d360eaa7a5a37365eb387985455c4&time=6b16682d
//
//音樂之聲
//https://ytcast.radio.cn/110/radios/40641/index_40641.m3u8?type=1&key=2b7ef709f814884480084174a770a8c7&time=6b1662d1
//
//
//經典音樂廣播
//https://ytcast.radio.cn/110/radios/40642/index_40642.m3u8?type=1&key=2da66c680b4544d4efa520fcb533ae89&time=6b1662d1
//
//
//
//上海經典947電台
//https://ytcast.radio.cn/64/radios/21316/index_21316.m3u8?type=1&key=d339d16c3a7bf35745ba75d814aeb01d&time=6b1675ac
//




// 音频文件 模拟 HTTP 广播
//ffmpeg -nostdin -hide_banner -loglevel warning \
//  -re -stream_loop -1 -i IELTS15_test2_audio1.mp3 \
//  -vn -c:a libmp3lame -b:a 128k -ar 44100 -ac 2 \
//  -write_xing 0 -id3v2_version 0 -flush_packets 1 \
//  -f mp3 -content_type audio/mpeg -listen 1 http://0.0.0.0:8001/stream.mp3


#include "Arduino.h"
#include "esp_arduino_version.h"
#if ESP_ARDUINO_VERSION_MAJOR >= 3
#include "ETH.h"
#include "SPI.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include <errno.h>
#include <atomic>
#include <NetworkServer.h>
#include "wav_http.h"
#else
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_eth.h"
#include "esp_eth_com.h"
#include "esp_eth_mac.h"
#include "esp_eth_phy.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "lwip/ip_addr.h"
#endif
#include "WiFi.h"
// Install the accompanying Audio.cpp over ESP32-audioI2S-master/src/Audio.cpp.
// Keep the replacement file outside the sketch root and its src directory.
#include "Audio.h"
#include "esp_task_wdt.h"
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <ctype.h>
#include <vector>
#include <utility>

#if ESP_ARDUINO_VERSION_MAJOR < 3
// This symbol exists in the accompanying replacement Audio.cpp.
extern const char *esp32RadioAudioPatch4096() __attribute__((weak));
extern uint32_t esp32RadioDecodedFrames() __attribute__((weak));
#endif

#define I2S_LRC       27  // connect to DAC pin LCK
#define I2S_DOUT      14  // connect to DAC pin DIN
#define I2S_BCLK      12  // connect to DAC pin BCK


// W5500 SPI（P4~P19 连续排针映射，保留 LED_PIN=2 与 RADIO_BOOT_PIN=0 不变）
constexpr int W5500_SCK  = 18;
constexpr int W5500_MISO = 19;
constexpr int W5500_MOSI = 17;
constexpr int W5500_CS   = 5;
constexpr int W5500_INT  = 16; // W5500 模块已有 10 kΩ 上拉
constexpr int W5500_RST  = 4;
constexpr int LED_PIN    = 2;
constexpr int RADIO_BOOT_PIN = 0;

constexpr size_t MAX_STATIONS = 10;
constexpr size_t MAX_URL_LENGTH = 300;
constexpr size_t MAX_STATION_NAME_BYTES = 64;

struct Station {
    String url;
    String name;
};

constexpr uint32_t ETH_TIMEOUT_MS = 12000;
constexpr uint32_t WIFI_TIMEOUT_MS = 15000;
constexpr uint32_t STREAM_TIMEOUT_MS = 15000;
constexpr uint32_t RETRY_DELAY_MS = 5000;
constexpr uint32_t IO_SERVICE_INTERVAL_MS = 10;
#if ESP_ARDUINO_VERSION_MAJOR < 3
constexpr int AUDIO_RAM_BUFFER_BYTES = 32 * 1024;
#else
// Audio 3.2.1 reserves 4 KiB of this allocation for contiguous decoder reads.
constexpr size_t AUDIO_RAM_BUFFER_BYTES = 48 * 1024;
constexpr size_t HLS_AAC_RAM_BUFFER_BYTES = 24 * 1024;
#endif

enum class NetworkPath { Ethernet, WiFi };
NetworkPath path = NetworkPath::Ethernet;
bool streamOpen = false;
bool streamVerified = false;
bool watchdogRegistered = false;
bool ledLight = false;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
constexpr uint32_t AUDIO_STATUS_INTERVAL_MS = 1000;
static std::atomic<uint32_t> pcmFramesProduced{0};
static std::atomic<uint32_t> chunkWaits{0};
static uint32_t lastPcmFrames = 0;
static uint32_t pcmFramesAtLastReport = 0;
static uint32_t lastAudioStatus = 0;
#else
uint32_t lastAudioTime = 0;
uint32_t lastDecodedFrames = 0;
#endif
uint32_t lastAudioProgress = 0;
uint32_t retryStarted = 0;
bool retryPending = false;
Preferences stationStorage;
WebServer stationWeb(80);
std::vector<Station> stations;
size_t stationIndex = 0;
String formToken;
bool networkOnline = false;
bool streamRetryPending = false;
uint8_t failedWiredChecks = 0;
uint32_t streamRetryStarted = 0;

enum IpField { IP_ADDRESS, IP_SUBNET, IP_GATEWAY, IP_DNS1, IP_DNS2, IP_FIELD_COUNT };
const char *const ipFieldNames[IP_FIELD_COUNT] = {"ip", "mask", "gateway", "dns1", "dns2"};
const char *const ipFieldLabels[IP_FIELD_COUNT] = {"IPv4 地址", "子网掩码", "网关", "DNS 1", "DNS 2（可选）"};

struct IpSettings {
    uint32_t values[IP_FIELD_COUNT];
    uint32_t fixed;  // 0: DHCP, 1: static IPv4
};

struct NetworkSettings {
    IpSettings wired;
    IpSettings wifi;
    char ssid[33];
    char passphrase[65];
};

NetworkSettings networkSettings = { {}, {}, "SSID_XXXX", "PASSXXXX" };
bool rebootPending = false;
uint32_t rebootRequestedAt = 0;

//推荐
//const char *radio = "http://vis.media-ice.musicradio.com/CapitalMP3";
//const char *radio = "http://s1.knixx.fm/dein_webradio_64.aac";          // 64 kbp/s aac+ 作者参考广播 翻墙  2022.11.20 测可用

//蜻蜓FM <http|https>
//const char *radio = "http://lhttp.qingting.fm/live/4804/64k.mp3"; //怀集音乐之声
constexpr char QINGCHEN_URL[] = "http://live.ximalaya.com/radio-first-page-app/live/1011/64.m3u8";
constexpr struct {
    const char *url;
    const char *name;
} BUILTIN_STATIONS[] = {
    {QINGCHEN_URL, "清晨音悦台"},
    {"http://live.ximalaya.com/radio-first-page-app/live/999/64.m3u8", "AsiaFM 亚洲粤语台"},
    {"http://radio.pull.hebtv.com/live/hebyy.m3u8", "河北音樂廣播"},
    {"http://brtv-radiolive.rbc.cn/alive/fm974.m3u8", "北京音樂廣播"},
};

//喜马拉雅 <http|https>
//const char *radio = "http://live.ximalaya.com/radio-first-page-app/live/58/64.m3u8";  //上海新闻广播
//const char *radio = "http://live.ximalaya.com/radio-first-page-app/live/966/64.m3u8"; //怀集音乐之声
//const char *radio = "http://live.ximalaya.com/radio-first-page-app/live/1011/64.m3u8"; //清晨音乐台

static Audio &radioAudio();
static bool validIpSettings(const IpSettings &settings);
static bool saveStations(const std::vector<Station> &list, size_t selected);
static size_t findStation(const String &url);
static void showStationPage(int status, const char *message, const Station *editing,
                            const char *originalUrl, const char *settingsSection = nullptr);
static void sendNetworkSection(String &page, const char *message, const char *settingsSection);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void sendAirplaySection(String &page, const char *message, const char *settingsSection);
#endif
static bool readActiveIpSettings(NetworkPath interfacePath, IpSettings &current);
static void appendIpFields(String &page, const char *title, const char *prefix,
                           NetworkPath interfacePath, const IpSettings &settings);
static bool readIpFields(const char *prefix, IpSettings &settings);

static Audio &radioAudio() {
    // The library constructor installs the I2S driver. Run it from setup().
    static Audio player;
    return player;
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
// Core 0 owns HTTP connections and input. Core 1 decodes and feeds I2S.
constexpr BaseType_t RECEIVER_CORE = 0;
constexpr uint8_t DECODER_CORE = 1;
static StaticSemaphore_t receiverMutexStorage;
static SemaphoreHandle_t receiverMutex;
static StaticSemaphore_t openCompleteStorage;
static SemaphoreHandle_t openComplete;
static const char *pendingUrl = nullptr;  // caller waits until connecttohost returns
static bool openSucceeded = false;
static bool receiverEnabled = false;  // protected by receiverMutex
static std::atomic<uint32_t> receivedBufferBytes{0};
static std::atomic<uint32_t> receiverCapacity{0};
static std::atomic<bool> receiverRunning{false};
static uint16_t wavServicePort = 8080; // 0 disables the listener
static std::atomic<bool> wavNetworkOnline{false};
static std::atomic<bool> wavPriority{false};
static std::atomic<bool> wavListening{false};
static std::atomic<uint32_t> wavEpoch{0};
static std::atomic<uint32_t> wavListenIp{0};

bool audio_radio_preempt_requested() {
    return wavPriority.load();
}
static uint32_t fillHighWater = 0;
static uint32_t lastStreamActivity = 0;

static std::atomic<bool> aacAllocationReported{false};

void audio_aac_allocation_failed(const char *function, unsigned line, size_t bytes) {
    if (aacAllocationReported.exchange(true)) return;
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    Serial.printf("AAC allocation failed at %s:%u, requested=%u B, free_internal=%u B, largest_internal=%u B\r\n",
                  function, line, static_cast<unsigned>(bytes),
                  static_cast<unsigned>(heap_caps_get_free_size(caps)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

static size_t stationBufferBytes(const char *url) {
    if (psramFound()) return AUDIO_RAM_BUFFER_BYTES;

    const char *schemeEnd = strstr(url, "://");
    if (!schemeEnd) return AUDIO_RAM_BUFFER_BYTES;
    const char *host = schemeEnd + 3;
    const char *path = host + strcspn(host, "/?#");
    if (*path != '/') return AUDIO_RAM_BUFFER_BYTES;
    const char *pathEnd = path + strcspn(path, "?#");

    for (const char *extension : {".m3u8", ".aac", ".aacp", ".m4a"}) {
        const size_t length = strlen(extension);
        if (static_cast<size_t>(pathEnd - path) >= length &&
            strncasecmp(pathEnd - length, extension, length) == 0) {
            return HLS_AAC_RAM_BUFFER_BYTES;
        }
    }
    return AUDIO_RAM_BUFFER_BYTES;
}

static void receiveAudio(void *) {
    Audio &player = radioAudio();
    for (;;) {
        xSemaphoreTake(receiverMutex, portMAX_DELAY);
        if (pendingUrl) {
            const size_t bytes = stationBufferBytes(pendingUrl);
            aacAllocationReported.store(false);
            openSucceeded = !wavPriority.load() && player.prepareStationInput(bytes);
            if (openSucceeded) {
                Serial.printf("Radio: input buffer=%u B, usable=%u B\r\n",
                              static_cast<unsigned>(bytes), static_cast<unsigned>(player.inBufferSize()));
                openSucceeded = player.connecttohost(pendingUrl);
            } else if (!wavPriority.load()) {
                Serial.printf("ERR RADIO: input buffer setup failed, requested=%u B\r\n", static_cast<unsigned>(bytes));
            }
            pendingUrl = nullptr;
            receiverEnabled = openSucceeded;
            receivedBufferBytes.store(0);
            receiverRunning.store(openSucceeded);
            xSemaphoreGive(openComplete);
        }
        const bool active = receiverEnabled && !wavPriority.load();
        if (active) {
            player.loop();
            receivedBufferBytes.store(player.inBufferFilled());
            receiverCapacity.store(player.inBufferSize());
            receiverRunning.store(player.isRunning());
        }
        xSemaphoreGive(receiverMutex);
        vTaskDelay(active ? 1 : pdMS_TO_TICKS(10));
    }
}
// A separate listener can accept and validate requests even while a station is connecting.
static void playWavRequest(NetworkClient &client) {
    Serial.printf("WAV HTTP: connection from %s:%u\r\n",
                  client.remoteIP().toString().c_str(), unsigned(client.remotePort()));
    WavHttpReader body(client, wavNetworkOnline);
    if (!body.readRequest()) {
        Serial.printf("WAV HTTP: 400 Bad Request (%s)\r\n", body.errorMessage());
        client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        Serial.println("WAV HTTP: closing rejected connection");
        return;
    }
    Serial.printf("WAV HTTP: %s %s (%s)\r\n", body.requestMethod, body.requestPath, body.framing());
    wavPriority.store(true);
    wavEpoch.fetch_add(1);
    if (body.expectContinue) client.print("HTTP/1.1 100 Continue\r\n\r\n");

    Audio &player = radioAudio();
    Serial.println("WAV HTTP: claiming audio output");
    xSemaphoreTake(receiverMutex, portMAX_DELAY);
    receiverEnabled = false;
    player.stopStation(true);
    receiverRunning.store(false);
    xSemaphoreGive(receiverMutex);
    Serial.println("WAV HTTP: radio stopped, waiting for WAV header");

    WavFormat format;
    const bool formatValid = wavNetworkOnline.load() && readWavFormat(body, format);
    if (formatValid) {
        Serial.printf("WAV HTTP: header accepted, rate=%u Hz, channels=%u, data_size=%lu\r\n",
                      unsigned(format.sampleRate), unsigned(format.channels),
                      static_cast<unsigned long>(format.dataSize));
    }
    const bool valid = formatValid && player.beginPushedPcm(format.sampleRate, format.channels);
    bool finished = false;
    uint64_t pcmQueued = 0;
    const char *endReason = "PCM initialization failed";
    if (valid) {
        Serial.printf("WAV: playing %u Hz, %u channel(s), 16-bit PCM\r\n",
                      unsigned(format.sampleRate), unsigned(format.channels));
        uint8_t data[1024];
        uint32_t remaining = format.dataSize;
        const bool indefinite = remaining == UINT32_MAX;
        uint32_t lastProgress = millis();
        while (wavNetworkOnline.load()) {
            if (!indefinite && !remaining) {
                finished = true;
                endReason = "WAV data complete";
                break;
            }
            int count = body.read(data, indefinite ? sizeof(data) : std::min<size_t>(sizeof(data), remaining));
            if (count <= 0) {
                finished = count == 0 && indefinite;
                endReason = finished ? "HTTP body complete" :
                    count < 0 ? body.errorMessage() : "HTTP body ended before WAV data completed";
                break;
            }
            if (!indefinite) remaining -= count;
            size_t offset = 0;
            while (offset < size_t(count) && wavNetworkOnline.load() && client.connected()) {
                const size_t accepted = player.pushPcm(data + offset, count - offset);
                offset += accepted;
                pcmQueued += accepted;
                if (accepted) lastProgress = millis();
                else if (millis() - lastProgress >= 5000) break;
                vTaskDelay(1);
            }
            if (offset != size_t(count)) {
                endReason = !wavNetworkOnline.load() ? "network offline" :
                            !client.connected() ? "peer disconnected" : "PCM buffer write timeout";
                break;
            }
        }
        if (!wavNetworkOnline.load()) endReason = "network offline";
    }
    if (finished && client.connected() && wavNetworkOnline.load()) {
        player.finishPushedPcm();
        const uint32_t start = millis();
        // Drain the ring and the I2S DMA queue for uploads that complete normally.
        while (!player.pushedPcmDrained() && client.connected() &&
               wavNetworkOnline.load() && millis() - start < 5000) vTaskDelay(1);
        const bool drained = player.pushedPcmDrained();
        if (!drained && client.connected()) endReason = "PCM drain interrupted";
        const uint32_t dmaMs = (8 * 1024 * 1000UL + format.sampleRate - 1) / format.sampleRate;
        const uint32_t drainStart = millis();
        while (drained && client.connected() && wavNetworkOnline.load() &&
               millis() - drainStart < dmaMs) vTaskDelay(1);
        if (client.connected()) {
            client.print(drained ? "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"
                                 : "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        }
    } else if (!formatValid) {
        endReason = !wavNetworkOnline.load() ? "network offline" :
                    body.errorMessage() ? body.errorMessage() : "invalid or unsupported PCM WAV header";
        Serial.printf("WAV HTTP: 400 Bad Request (%s)\r\n", endReason);
        if (client.connected()) client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    } else if (!valid) {
        Serial.println("WAV HTTP: 503 Service Unavailable (PCM output initialization failed)");
        if (client.connected()) client.print("HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    }

    Serial.printf("WAV HTTP: closing connection, reason=%s, pcm_queued=%llu B, peer=%s\r\n",
                  endReason, static_cast<unsigned long long>(pcmQueued),
                  client.connected() ? "connected" : "disconnected");
    xSemaphoreTake(receiverMutex, portMAX_DELAY);
    player.stopStation(true);
    receiverRunning.store(false);
    wavEpoch.fetch_add(1);
    wavPriority.store(false);
    xSemaphoreGive(receiverMutex);
    Serial.println("WAV: ended; resuming radio");
}

static void serveWav(void *) {
    NetworkServer server(wavServicePort, 1);
    int lastListenError = 0;
    int lastAcceptError = 0;
    bool listenFailureReported = false;
    Serial.printf("WAV HTTP: worker started, waiting for network, port=%u\r\n", unsigned(wavServicePort));
    for (;;) {
        if (!wavNetworkOnline.load()) {
            if (server) {
                server.stop();
                Serial.printf("WAV HTTP: listener stopped, network offline, port=%u\r\n", unsigned(wavServicePort));
            }
            wavListening.store(false);
            listenFailureReported = false;
            lastAcceptError = 0;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!server) {
            errno = 0;
            server.begin();
            const int error = errno;
            wavListening.store(bool(server));
            if (!server) {
                if (!listenFailureReported || error != lastListenError) {
                    Serial.printf("WAV HTTP: listen failed, ip=%s, port=%u, errno=%d (%s)\r\n",
                                  IPAddress(wavListenIp.load()).toString().c_str(),
                                  unsigned(wavServicePort), error, strerror(error));
                    lastListenError = error;
                    listenFailureReported = true;
                }
                server.stop(); // begin() can leave an unbound socket open on failure.
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            listenFailureReported = false;
            lastAcceptError = 0;
            Serial.printf("WAV HTTP: listening on %s:%u (POST/PUT /airplay)\r\n",
                          IPAddress(wavListenIp.load()).toString().c_str(), unsigned(wavServicePort));
        }
        errno = 0;
        NetworkClient client = server.accept();
        const int acceptError = errno;
        if (client.fd() >= 0) {
            lastAcceptError = 0;
            playWavRequest(client);
            client.stop();
            Serial.printf("WAV HTTP: connection closed, listener ready on port %u\r\n", unsigned(wavServicePort));
        } else if (acceptError && acceptError != EAGAIN && acceptError != EWOULDBLOCK && acceptError != EINTR) {
            if (lastAcceptError != acceptError) {
                Serial.printf("WAV HTTP: accept failed, port=%u, errno=%d (%s)\r\n",
                              unsigned(wavServicePort), acceptError, strerror(acceptError));
                lastAcceptError = acceptError;
            }
            if (acceptError == EBADF || acceptError == ENOTSOCK || acceptError == EINVAL) {
                server.stop();
                wavListening.store(false);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
#endif

static void stopRadio() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    xSemaphoreTake(receiverMutex, portMAX_DELAY);
    receiverEnabled = false;
    if (!wavPriority.load()) radioAudio().stopStation();
    receiverRunning.store(false);
    xSemaphoreGive(receiverMutex);
#else
    radioAudio().stopSong();
#endif
}

static bool validUnicast(uint32_t value) {
    const IPAddress ip(value);
    return ip[0] > 0 && ip[0] < 224 && ip[0] != 127;
}

static bool validIpSettings(const IpSettings &settings) {
    if (settings.fixed == 0) return true;
    if (settings.fixed != 1) return false;
    const auto &values = settings.values;
    if (!validUnicast(values[IP_ADDRESS]) || !validUnicast(values[IP_GATEWAY]) ||
        !validUnicast(values[IP_DNS1]) || (values[IP_DNS2] && !validUnicast(values[IP_DNS2]))) return false;

    const IPAddress mask(values[IP_SUBNET]);
    const uint32_t maskBits = (uint32_t(mask[0]) << 24) | (uint32_t(mask[1]) << 16) |
                              (uint32_t(mask[2]) << 8) | mask[3];
    const uint32_t hostBits = ~maskBits;
    return maskBits && !(hostBits & (hostBits + 1)) &&
           values[IP_ADDRESS] != values[IP_GATEWAY] &&
           ((values[IP_ADDRESS] ^ values[IP_GATEWAY]) & values[IP_SUBNET]) == 0;
}

static bool validWifiPassword(const String &password) {
    const size_t length = password.length();
    if (length < 8 || length > 64) return false;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = password[i];
        if (c < 32 || c > 126 || (length == 64 && !isxdigit(c))) return false;
    }
    return true;
}

static void loadNetworkSettings() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    wavServicePort = stationStorage.getUShort("wav_port", 8080);
    if (wavServicePort == 80) wavServicePort = 8080;
#endif
    NetworkSettings stored = {};
    if (stationStorage.getBytesLength("network-v1") != sizeof(stored) ||
        stationStorage.getBytes("network-v1", &stored, sizeof(stored)) != sizeof(stored)) return;

    if (!stored.ssid[0] || !memchr(stored.ssid, 0, sizeof(stored.ssid)) ||
        !memchr(stored.passphrase, 0, sizeof(stored.passphrase)) ||
        (stored.passphrase[0] && !validWifiPassword(stored.passphrase)) ||
        !validIpSettings(stored.wired) || !validIpSettings(stored.wifi)) return;
    networkSettings = stored;
}

static void feedWatchdog() {
    if (watchdogRegistered) {
        esp_task_wdt_reset();
    }
}

#if ESP_ARDUINO_VERSION_MAJOR < 3
extern bool tcpipInit();  // Arduino-ESP32 2.x initializes its DNS event group here.

static esp_eth_handle_t wiredDriver = nullptr;
static esp_netif_t *wiredNetif = nullptr;
static bool wiredStarted = false;

static esp_err_t configureLegacyWired(const IpSettings &settings) {
    if (!settings.fixed) return ESP_OK;
    esp_err_t result = esp_netif_dhcpc_stop(wiredNetif);
    if (result != ESP_OK && result != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) return result;

    const auto &values = settings.values;
    esp_netif_ip_info_t info = {};
    info.ip.addr = values[IP_ADDRESS];
    info.netmask.addr = values[IP_SUBNET];
    info.gw.addr = values[IP_GATEWAY];
    result = esp_netif_set_ip_info(wiredNetif, &info);
    if (result != ESP_OK) return result;

    esp_netif_dns_info_t dns = {};
    dns.ip.type = IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = values[IP_DNS1];
    result = esp_netif_set_dns_info(wiredNetif, ESP_NETIF_DNS_MAIN, &dns);
    if (result != ESP_OK) return result;
    dns.ip.u_addr.ip4.addr = values[IP_DNS2] ? values[IP_DNS2] : values[IP_DNS1];
    return esp_netif_set_dns_info(wiredNetif, ESP_NETIF_DNS_BACKUP, &dns);
}

static esp_err_t installW5500() {
    // WiFiClient resolves station hostnames through Arduino even with Wi-Fi off.
    // Initialize that shared network layer before starting the native W5500 driver.
    if (!tcpipInit()) {
        Serial.println("W5500: Arduino network initialization failed");
        return ESP_FAIL;
    }
    esp_err_t result = gpio_install_isr_service(0);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return result;

    spi_bus_config_t bus = {};
    bus.sclk_io_num = W5500_SCK;
    bus.miso_io_num = W5500_MISO;
    bus.mosi_io_num = W5500_MOSI;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    result = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    if (result != ESP_OK) return result;

    spi_device_interface_config_t device = {};
    device.command_bits = 16; // W5500 register address
    device.address_bits = 8;  // W5500 control byte
    device.clock_speed_hz = 10000000;
    device.spics_io_num = W5500_CS;
    device.queue_size = 16;
    spi_device_handle_t spi = nullptr;
    result = spi_bus_add_device(SPI3_HOST, &device, &spi);
    if (result != ESP_OK) {
        spi_bus_free(SPI3_HOST);
        return result;
    }

    eth_mac_config_t macConfig = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phyConfig = ETH_PHY_DEFAULT_CONFIG();
    phyConfig.phy_addr = 1;
    phyConfig.reset_gpio_num = W5500_RST;
    eth_w5500_config_t w5500 = ETH_W5500_DEFAULT_CONFIG(spi);
    w5500.int_gpio_num = W5500_INT;

    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500, &macConfig);
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phyConfig);
    esp_eth_handle_t driver = nullptr;
    decltype(esp_eth_new_netif_glue(driver)) glue = nullptr;
    esp_netif_t *netif = nullptr;
    uint8_t address[6];

    result = ESP_ERR_NO_MEM;
    if (mac && phy) {
        esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
        result = esp_eth_driver_install(&config, &driver);
    }
    if (result == ESP_OK) result = esp_read_mac(address, ESP_MAC_ETH);
    if (result == ESP_OK) result = esp_eth_ioctl(driver, ETH_CMD_S_MAC_ADDR, address);
    if (result == ESP_OK) {
        esp_netif_config_t config = ESP_NETIF_DEFAULT_ETH();
        netif = esp_netif_new(&config);
        glue = esp_eth_new_netif_glue(driver);
        result = netif && glue ? esp_netif_attach(netif, glue) : ESP_ERR_NO_MEM;
    }

    if (result == ESP_OK) {
        wiredDriver = driver;
        wiredNetif = netif;
    } else {
        if (glue) esp_eth_del_netif_glue(glue);
        if (netif) esp_netif_destroy(netif);
        if (driver) esp_eth_driver_uninstall(driver);
        if (phy) phy->del(phy);
        if (mac) mac->del(mac);
        spi_bus_remove_device(spi);
        spi_bus_free(SPI3_HOST);
    }
    return result;
}
#endif

static bool startWired() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (!ETH.begin(ETH_PHY_W5500, 1, W5500_CS, W5500_INT, W5500_RST, SPI)) return false;
    if (!networkSettings.wired.fixed) return true;
    const auto &ip = networkSettings.wired.values;
    return ETH.config(IPAddress(ip[IP_ADDRESS]), IPAddress(ip[IP_GATEWAY]), IPAddress(ip[IP_SUBNET]),
                      IPAddress(ip[IP_DNS1]), IPAddress(ip[IP_DNS2] ? ip[IP_DNS2] : ip[IP_DNS1]));
#else
    esp_err_t result = wiredDriver ? ESP_OK : installW5500();
    if (result == ESP_OK) result = configureLegacyWired(networkSettings.wired);
    if (result == ESP_OK) result = esp_eth_start(wiredDriver);
    if (result != ESP_OK) {
        Serial.print("W5500: ");
        Serial.println(esp_err_to_name(result));
        return false;
    }
    wiredStarted = true;
    return true;
#endif
}

static void stopWired() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ETH.end();
#else
    if (wiredStarted) {
        const esp_err_t result = esp_eth_stop(wiredDriver);
        if (result != ESP_OK) {
            Serial.print("W5500 stop: ");
            Serial.println(esp_err_to_name(result));
        }
        wiredStarted = false;
    }
#endif
}

static IPAddress wiredIP() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (ETH.linkUp() && ETH.hasIP()) return ETH.localIP();
#else
    esp_netif_ip_info_t info = {};
    if (wiredStarted && esp_netif_is_netif_up(wiredNetif) &&
        esp_netif_get_ip_info(wiredNetif, &info) == ESP_OK) {
        return IPAddress(info.ip.addr);
    }
#endif
    return IPAddress(0, 0, 0, 0);
}

static bool networkReady() {
    const IPAddress noAddress(0, 0, 0, 0);
    if (path == NetworkPath::Ethernet) {
        return wiredIP() != noAddress;
    }
    return WiFi.status() == WL_CONNECTED && WiFi.localIP() != noAddress;
}

static bool validStationUrl(const String &url) {
    if (url.length() > MAX_URL_LENGTH) return false;
    const int hostStart = url.startsWith("https://") ? 8 : url.startsWith("http://") ? 7 : 0;
    if (!hostStart || url.length() <= hostStart || strchr("/?#:", url[hostStart])) return false;
    for (size_t i = 0; i < url.length(); ++i) {
        const unsigned char c = url[i];
        if (c <= ' ' || c == 127) return false;
    }
    return true;
}

static bool validStationName(const String &name) {
    if (name.length() > MAX_STATION_NAME_BYTES) return false;
    for (size_t i = 0; i < name.length(); ++i) {
        const unsigned char c = name[i];
        if (c < ' ' || c == 127) return false;
    }
    return true;
}

static void loadStations() {
    for (const auto &preset : BUILTIN_STATIONS) {
        stations.push_back({String(preset.url), String(preset.name)});
    }
    if (!stationStorage.begin("radio", false)) {
        Serial.println("Radio: could not open station storage");
        return;
    }

    const String stored = stationStorage.getString("stations", "");
    const bool presetsInitialized = stationStorage.getBool("presets_v2", false);
    const bool presetUrlsMigrated = stationStorage.getBool("preset_http", false);
    if (stored.isEmpty()) {
        if (!presetsInitialized) stationStorage.putBool("presets_v2", true);
        if (!presetUrlsMigrated) stationStorage.putBool("preset_http", true);
        return;
    }
    const int firstLine = stored.indexOf('\n');
    if (firstLine < 1) return;

    size_t selected = 0;
    for (int i = 0; i < firstLine; ++i) {
        const char c = stored[i];
        if (c < '0' || c > '9') return;
        selected = selected * 10 + (c - '0');
        if (selected >= MAX_STATIONS) return;
    }

    std::vector<Station> loaded;
    for (int start = firstLine + 1; start < stored.length();) {
        const int end = stored.indexOf('\n', start);
        if (end < 0 || loaded.size() == MAX_STATIONS) return;
        const String line = stored.substring(start, end);
        const int separator = line.indexOf('\t');
        Station station;
        // Entries saved by older firmware contain only a URL.
        station.url = separator < 0 ? line : line.substring(0, separator);
        if (separator >= 0) station.name = line.substring(separator + 1);
        if (!validStationUrl(station.url) || !validStationName(station.name)) return;
        loaded.push_back(std::move(station));
        start = end + 1;
    }
    if (loaded.empty() ? selected != 0 : selected >= loaded.size()) return;
    stations.swap(loaded);
    stationIndex = selected;

    bool changed = false;
    if (!presetUrlsMigrated) {
        for (const auto &preset : BUILTIN_STATIONS) {
            const String httpUrl(preset.url);
            const String previousUrl = String("https://") + httpUrl.substring(sizeof("http://") - 1);
            const size_t oldIndex = findStation(previousUrl);
            if (oldIndex == stations.size()) continue;

            const size_t httpIndex = findStation(httpUrl);
            if (httpIndex == stations.size()) {
                stations[oldIndex].url = httpUrl;
            } else {
                if (stationIndex == oldIndex) stationIndex = httpIndex;
                if (oldIndex < stationIndex) --stationIndex;
                stations.erase(stations.begin() + oldIndex);
            }
            changed = true;
        }
    }
    if (!presetsInitialized) {
        for (const auto &preset : BUILTIN_STATIONS) {
            if (stations.size() >= MAX_STATIONS) break;
            if (findStation(String(preset.url)) == stations.size()) {
                stations.push_back({String(preset.url), String(preset.name)});
                changed = true;
            }
        }
    }
    if (!changed || saveStations(stations, stationIndex)) {
        if (!presetsInitialized) stationStorage.putBool("presets_v2", true);
        if (!presetUrlsMigrated) stationStorage.putBool("preset_http", true);
    } else {
        Serial.println("Radio: could not save built-in station presets");
    }
}

static bool saveStations(const std::vector<Station> &list, size_t selected) {
    // Store the list and index together so a reboot cannot restore mismatched values.
    size_t size = 3;
    for (const Station &station : list) {
        size += station.url.length() + station.name.length() + 2;
    }
    String stored;
    if (!stored.reserve(size)) return false;
    stored += String(selected);
    stored += '\n';
    for (const Station &station : list) {
        stored += station.url;
        if (!station.name.isEmpty()) {
            stored += '\t';
            stored += station.name;
        }
        stored += '\n';
    }
    return stationStorage.putString("stations", stored.c_str()) == stored.length();
}

static void changeStream() {
    if (streamOpen) stopRadio();
    streamOpen = false;
    streamVerified = false;
    streamRetryPending = false;
}

static bool selectStation(size_t selected) {
    if (selected != stationIndex && !saveStations(stations, selected)) return false;
    stationIndex = selected;
    changeStream();
    Serial.print("Radio: selected station ");
    Serial.println(selected + 1);
    return true;
}

static String escapeHtml(const String &value) {
    String encoded;
    for (size_t i = 0; i < value.length(); ++i) {
        switch (value[i]) {
            case '&': encoded += F("&amp;"); break;
            case '<': encoded += F("&lt;"); break;
            case '>': encoded += F("&gt;"); break;
            case '"': encoded += F("&quot;"); break;
            case '\'': encoded += F("&#39;"); break;
            default: encoded += value[i]; break;
        }
    }
    return encoded;
}

static void showStationPage(int status, const char *message, const Station *editing,
                            const char *originalUrl, const char *settingsSection) {
    String page = F(
        "<!doctype html><html lang='zh-CN'><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>网络收音机</title><style>"
        "*{box-sizing:border-box}"
        "body{font:15px/1.5 system-ui,sans-serif;color:#24313b;background:#f4f6f8;margin:0}"
        ".page{max-width:112rem;margin:auto;padding:1.5rem}"
        "header{display:flex;align-items:baseline;justify-content:space-between;gap:1rem;margin-bottom:1rem}"
        "h1{font-size:1.5rem;margin:0}header nav{display:flex;gap:1rem;flex-wrap:wrap}"
        "a{color:#175f94}h2{font-size:1.18rem;margin:0 0 1rem}h3{font-size:1rem;margin:1.25rem 0 .5rem}"
        ".dashboard{display:grid;grid-template-columns:minmax(0,.9fr) minmax(0,1.15fr) minmax(0,1.25fr);"
        "gap:1rem;align-items:start}"
        "section{min-width:0;background:#fff;border:1px solid #dce2e7;border-radius:.6rem;padding:1.15rem}"
        "section p{margin:.65rem 0;overflow-wrap:anywhere}section form{margin:.75rem 0}"
        "input,button,select{font:inherit;padding:.42rem .55rem;border:1px solid #c6d0d8;border-radius:.3rem}"
        "input:not([type=checkbox]),select{min-width:0;width:100%;background:#fff}"
        "button{background:#f2f6f9;color:#24313b;border-color:#c6d0d8;cursor:pointer;white-space:nowrap}"
        "button:hover{background:#e2edf5}button:focus-visible,a:focus-visible,input:focus-visible,select:focus-visible{outline:2px solid #175f94;outline-offset:2px}"
        "fieldset{margin:.85rem 0;padding:.75rem;min-width:0;border:1px solid #dce2e7;border-radius:.4rem}"
        "fieldset legend{font-weight:600;padding:0 .3rem}fieldset label{display:grid;grid-template-columns:6rem minmax(0,1fr);gap:.4rem;align-items:center;margin:.5rem 0}"
        "fieldset label:has(input[type=checkbox]){display:flex;align-items:center;gap:.4rem}"
        ".add-field{display:block;margin:.5rem 0}.add-field label{display:block;margin-bottom:.2rem}"
        ".station-list{margin:1rem 0;padding:0;list-style:none}"
        ".station-list li{padding:.8rem 0;border-bottom:1px solid #e0e6ea}"
        ".station-row{display:grid;gap:.5rem}.station-row form{display:flex;gap:.4rem;flex-wrap:wrap;margin:0}"
        ".station-info{overflow-wrap:anywhere}.station-url{display:block;color:#56636e;margin-top:.25rem}"
        ".selected{display:inline-block;margin-inline-start:.5rem;padding:.05rem .35rem;background:#e6f2e9;color:#27633b;border-radius:.25rem}"
        "[role=alert],[role=status]{padding:.65rem;background:#edf5fa;border-radius:.3rem}"
        "pre{font-size:.83rem;white-space:pre-wrap;overflow-wrap:anywhere;background:#f1f4f7;padding:.75rem;border-radius:.3rem}"
        "code{overflow-wrap:anywhere}dt{font-weight:600}dd{margin:0 0 .75rem}"
        "@media(min-width:1500px){.station-row{grid-template-columns:minmax(0,1fr) auto;align-items:center}}"
        "@media(max-width:1050px){.dashboard{grid-template-columns:repeat(2,minmax(0,1fr))}#wav{grid-column:1/-1}}"
        "@media(max-width:700px){.page{padding:.75rem}header{display:block}header nav{margin-top:.5rem}.dashboard{grid-template-columns:1fr}#wav{grid-column:auto}section{padding:1rem}}"
        "</style><div class='page'><header><h1>网络收音机</h1><nav>"
        "<a href='#network'>网络配置</a><a href='#radio'>电台配置</a>");
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    page += F("<a href='#wav'>AirPlay 配置</a>");
#endif
    page += F("</nav></header><main class='dashboard'>");
    stationWeb.sendHeader("Cache-Control", "no-store");
    stationWeb.setContentLength(CONTENT_LENGTH_UNKNOWN);
    stationWeb.send(status, "text/html; charset=utf-8", page);
    page = "";
    sendNetworkSection(page, message, settingsSection);
    page += F("<section id='radio'><h2>电台配置</h2>");
    const String token = String(F("<input type='hidden' name='token' value='")) + formToken + F("'>");
    if (*message && !settingsSection) {
        page += F("<p role='alert'>");
        page += message;
        page += F("</p>");
    }
    page += editing ? F("<h2>编辑电台</h2><form method='post' action='/update'>") :
                      F("<form method='post' action='/add'>");
    page += token;
    if (editing) {
        page += F("<input type='hidden' name='original' value=\"");
        page += escapeHtml(originalUrl);
        page += F("\">");
    }
    page += F("<div class='add-field'><label for='name'>备注名（可选）</label>"
              "<input id='name' name='name' type='text' maxlength='");
    page += String(MAX_STATION_NAME_BYTES);
    page += F("' value=\"");
    if (editing) page += escapeHtml(editing->name);
    page += F("\"></div><div class='add-field'><label for='url'>电台 URL</label>"
              "<input id='url' name='url' type='url' placeholder='http://' required maxlength='");
    page += String(MAX_URL_LENGTH);
    page += F("' value=\"");
    if (editing) page += escapeHtml(editing->url);
    page += F("\"></div>");
    page += editing ? F("<button>保存</button> <a href='/'>取消</a></form>") :
                      F("<button>添加</button></form>");
    stationWeb.sendContent(page);
    page = "";
    if (stations.empty()) {
        page += F("<p>暂无电台</p>");
    } else {
        page += F("<ol class='station-list'>");
        for (size_t i = 0; i < stations.size(); ++i) {
            const Station &station = stations[i];
            const String url = escapeHtml(station.url);
            page += F("<li><div class='station-row'><div class='station-info'>");
            if (station.name.isEmpty()) {
                page += url;
            } else {
                page += F("<strong>");
                page += escapeHtml(station.name);
                page += F("</strong>");
            }
            if (i == stationIndex) page += F("<small class='selected'>已选中</small>");
            if (!station.name.isEmpty()) {
                page += F("<small class='station-url'>");
                page += url;
                page += F("</small>");
            }
            page += F("</div><form method='post' action='/play'>");
            page += token;
            page += F("<input type='hidden' name='url' value=\"");
            page += url;
            page += F("\"><button type='submit'>播放</button>"
                      "<button type='submit' formaction='/edit'>编辑</button>"
                      "<button type='submit' formaction='/delete'>删除</button></form></div></li>");
            stationWeb.sendContent(page);
            page = "";
        }
        page += F("</ol><p>短按设备上的 BOOT 键切换到下一台。</p>");
    }
    page += F("</section>");
    stationWeb.sendContent(page);
    page = "";
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    sendAirplaySection(page, message, settingsSection);
#endif
    stationWeb.sendContent("</main></div></html>");
    stationWeb.sendContent("");
}

static void showStations(int status, const char *message) {
    showStationPage(status, message, nullptr, "");
}

static bool readActiveIpSettings(NetworkPath interfacePath, IpSettings &current) {
    if (!networkOnline || path != interfacePath || !networkReady()) return false;
    auto &values = current.values;
    if (interfacePath == NetworkPath::WiFi) {
        values[IP_ADDRESS] = WiFi.localIP();
        values[IP_SUBNET] = WiFi.subnetMask();
        values[IP_GATEWAY] = WiFi.gatewayIP();
        values[IP_DNS1] = WiFi.dnsIP(0);
        values[IP_DNS2] = WiFi.dnsIP(1);
        return true;
    }

#if ESP_ARDUINO_VERSION_MAJOR >= 3
    values[IP_ADDRESS] = ETH.localIP();
    values[IP_SUBNET] = ETH.subnetMask();
    values[IP_GATEWAY] = ETH.gatewayIP();
    values[IP_DNS1] = ETH.dnsIP(0);
    values[IP_DNS2] = ETH.dnsIP(1);
#else
    esp_netif_ip_info_t info = {};
    if (esp_netif_get_ip_info(wiredNetif, &info) != ESP_OK) return false;
    values[IP_ADDRESS] = info.ip.addr;
    values[IP_SUBNET] = info.netmask.addr;
    values[IP_GATEWAY] = info.gw.addr;
    esp_netif_dns_info_t dns = {};
    if (esp_netif_get_dns_info(wiredNetif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == IPADDR_TYPE_V4) {
        values[IP_DNS1] = dns.ip.u_addr.ip4.addr;
    }
    if (esp_netif_get_dns_info(wiredNetif, ESP_NETIF_DNS_BACKUP, &dns) == ESP_OK &&
        dns.ip.type == IPADDR_TYPE_V4) {
        values[IP_DNS2] = dns.ip.u_addr.ip4.addr;
    }
#endif
    return values[IP_ADDRESS] != 0;
}

static void appendIpFields(String &page, const char *title, const char *prefix,
                           NetworkPath interfacePath, const IpSettings &settings) {
    IpSettings current = {};
    const bool connected = readActiveIpSettings(interfacePath, current);
    const auto &displayed = settings.fixed ? settings : current;
    page += F("<fieldset><legend>");
    page += title;
    page += connected ? F("</legend><p>已连接</p>") : F("</legend><p>未连接</p>");
    page += F("<label>地址分配 <select name='");
    page += prefix;
    page += F("mode'><option value='dhcp'>DHCP</option><option value='static'");
    if (settings.fixed) page += F(" selected");
    page += F(">静态 IP</option></select></label>");

    for (size_t i = 0; i < IP_FIELD_COUNT; ++i) {
        page += F("<label>");
        page += ipFieldLabels[i];
        page += F(" <input name='");
        page += prefix;
        page += ipFieldNames[i];
        page += F("' inputmode='decimal' maxlength='15' value='");
        if (displayed.values[i]) page += IPAddress(displayed.values[i]).toString();
        page += F("'></label>");
    }
    page += F("</fieldset>");
}

static void appendSettingsMessage(String &page, const char *message, const char *settingsSection,
                                  const char *section) {
    if (settingsSection && !strcmp(settingsSection, section) && *message) {
        page += F("<p role='status'>");
        page += escapeHtml(message);
        page += F("</p>");
    }
}

// Stream each column in order to limit peak heap usage.
static void sendNetworkSection(String &page, const char *message, const char *settingsSection) {
    page += F("<section id='network'><h2>网络配置</h2>");
    appendSettingsMessage(page, message, settingsSection, "network");
    page += F("<p>选择 DHCP 时，地址、网关和 DNS 由路由器分配。</p>"
              "<form method='post' action='/#network'>"
              "<input type='hidden' name='settings' value='network'>"
              "<input type='hidden' name='token' value='");
    page += formToken;
    page += F("'>");
    appendIpFields(page, "有线 · W5500", "eth_", NetworkPath::Ethernet, networkSettings.wired);
    appendIpFields(page, "无线 · Wi-Fi", "wifi_", NetworkPath::WiFi, networkSettings.wifi);
    page += F("<fieldset><legend>Wi-Fi 凭据</legend>"
              "<label>SSID <input name='ssid' maxlength='32' required value=\"");
    page += escapeHtml(networkSettings.ssid);
    page += F("\"></label><label>Wi-Fi 密码 <input name='password' type='text' maxlength='64'"
              " autocomplete='off' autocapitalize='off' spellcheck='false' value=\"");
    page += escapeHtml(networkSettings.passphrase);
    page += F("\"></label>"
              "<label><input type='checkbox' name='open'> 无密码网络（清空密码）</label>"
              "</fieldset><button>保存网络设置并重启</button></form></section>");
    stationWeb.sendContent(page);
    page = "";
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void sendAirplaySection(String &page, const char *message, const char *settingsSection) {
    page += F("<section id='wav'><h2>AirPlay 配置</h2>");
    appendSettingsMessage(page, message, settingsSection, "wav");
    page += F("<form method='post' action='/#wav'>"
              "<input type='hidden' name='settings' value='wav'>"
              "<input type='hidden' name='token' value='");
    page += formToken;
    page += F("'><label>服务端口 <input type='number' name='port' min='0' max='65535' required value='");
    page += String(wavServicePort);
    page += F("'></label><p>0 关闭服务，80 保留给网页管理。</p>"
              "<button>保存 WAV 端口并重启</button></form><p>状态：");
    page += !wavServicePort ? "已关闭" : wavPriority.load() ? "WAV 优先播放" :
            wavListening.load() ? "正在监听，等待连接" : "未监听";
    page += F("</p>");
    const uint32_t address = wavNetworkOnline.load() ? wavListenIp.load() : 0;
    const String ip = address ? IPAddress(address).toString() : String("ESP32_IP");
    const String port = wavServicePort ? String(wavServicePort) : String("PORT");
    const String endpoint = String("http://") + ip + ":" + port + "/airplay";
    page += F("<p>推送地址 <code>");
    page += endpoint;
    page += F("</code></p><h3>HTTP 接收格式</h3>"
              "<p>发送端主动建立 TCP 连接并向 ESP32 推送 WAV。支持 HTTP/1.1 或 HTTP/1.0，"
              "POST 和 PUT 均可，路径为 /airplay。</p>"
              "<p>实时流推荐 HTTP/1.1 Chunked 上传。请求头示例（每行以 CRLF 结束，最后空一行）：</p>"
              "<pre>POST /airplay HTTP/1.1\\r\\n\nHost: ");
    page += ip;
    page += ':';
    page += port;
    page += F("\\r\\n\nContent-Type: audio/wav\\r\\n\nTransfer-Encoding: chunked\\r\\n\n"
              "Connection: close\\r\\n\n\\r\\n</pre>"
              "<p>Chunked 请求不带 Content-Length，无需认证头、Expect 或 User-Agent，也无需等待服务端响应即可继续发送。"
              "支持已知 Content-Length 的普通 WAV 上传。每个 chunk 以十六进制长度和 CRLF 开始，"
              "后跟相应长度的二进制数据及 CRLF。分块边界可任意拆分 WAV 头或 PCM，4096 字节分块可用。</p>"
              "<h3>WAV 音频格式</h3><dl>"
              "<dt>容器与编码</dt><dd>RIFF/WAVE，fmt 音频格式 1（PCM），有符号 16 位小端序。</dd>"
              "<dt>采样率</dt><dd>8000 至 48000 Hz，例如 44100 Hz。</dd>"
              "<dt>声道</dt><dd>1 或 2，双声道按 L、R 交错排列。</dd>"
              "<dt>长度</dt><dd>实时 WAV 的 RIFF ChunkSize 和 data SubchunkSize 可设置为 0xFFFFFFFF。"
              "普通 WAV 也可填写实际长度。</dd>"
              "<dt>44.1 kHz 双声道实例</dt><dd>ByteRate = 176400 字节/秒，BlockAlign = 4 字节。"
              "标准 WAV 头为 44 字节，字段均为小端序：</dd></dl>"
              "<pre>52 49 46 46 FF FF FF FF 57 41 56 45 66 6D 74 20\n"
              "10 00 00 00 01 00 02 00 44 AC 00 00 10 B1 02 00\n"
              "04 00 10 00 64 61 74 61 FF FF FF FF</pre>"
              "<h3>请求体示例</h3><pre>2c\\r\\n\n&lt;44 字节二进制 WAV 头&gt;\\r\\n\n"
              "1000\\r\\n\n&lt;4096 字节二进制 PCM&gt;\\r\\n\n"
              "...（持续发送 PCM）...\n0\\r\\n\\r\\n</pre>"
              "<p>实际传输使用二进制 WAV/PCM，以上十六进制只用于说明头部字节。"
              "开始或恢复播放时建立新连接并发送新请求与 WAV 头。"
              "暂停或停止时发送终结块并关闭 TCP 连接，ESP32 自动恢复原电台。</p>"
              "<h3>FFmpeg 推送示例</h3><pre>ffmpeg -re -i input.wav -c:a pcm_s16le -ar 44100 -ac 2 "
              "-f wav -method POST -content_type audio/wav ");
    page += endpoint;
    page += F("</pre><p>请求错误会返回 HTTP 400，音频初始化失败返回 503，PCM 排空失败返回 500。"
              "正常上传结束且连接保持时返回 200，收到断开事件后恢复广播。</p></section>");
    stationWeb.sendContent(page);
    page = "";
}
#endif

static bool readIpFields(const char *prefix, IpSettings &settings) {
    const String mode = stationWeb.arg(String(prefix) + "mode");
    if (mode != "dhcp" && mode != "static") return false;
    settings.fixed = mode == "static";
    if (!settings.fixed) return true;
    for (size_t i = 0; i < IP_FIELD_COUNT; ++i) {
        String value = stationWeb.arg(String(prefix) + ipFieldNames[i]);
        value.trim();
        IPAddress parsed;
        if (value.isEmpty()) {
            settings.values[i] = 0;
        } else if (parsed.fromString(value.c_str()) && parsed.toString() == value) {
            settings.values[i] = static_cast<uint32_t>(parsed);
        } else {
            return false;
        }
    }
    return validIpSettings(settings);
}

static void saveNetworkSettings() {
    if (stationWeb.arg("token") != formToken) {
        showStationPage(403, "页面已过期，请重新操作。", nullptr, "", "network");
        return;
    }

    NetworkSettings updated = networkSettings;
    const String ssid = stationWeb.arg("ssid");
    // WebServer already decodes the form once. Spaces may be part of the credentials.
    const String password = stationWeb.arg("password");
    if (ssid.isEmpty() || ssid.length() >= sizeof(updated.ssid)) {
        showStationPage(400, "SSID 长度必须为 1 至 32 字节。", nullptr, "", "network");
        return;
    }
    strlcpy(updated.ssid, ssid.c_str(), sizeof(updated.ssid));
    if (stationWeb.hasArg("open")) {
        memset(updated.passphrase, 0, sizeof(updated.passphrase));
    } else if (!password.isEmpty()) {
        if (!validWifiPassword(password)) {
            showStationPage(400, "Wi-Fi 密码须为 8 至 63 个可打印 ASCII 字符，或 64 位十六进制密钥。", nullptr, "", "network");
            return;
        }
        memset(updated.passphrase, 0, sizeof(updated.passphrase));
        strlcpy(updated.passphrase, password.c_str(), sizeof(updated.passphrase));
    }

    if (!readIpFields("eth_", updated.wired) || !readIpFields("wifi_", updated.wifi)) {
        showStationPage(400, "请检查静态 IPv4、子网掩码、同网段网关和 DNS。DNS 2 可留空。", nullptr, "", "network");
        return;
    }
    if (stationStorage.putBytes("network-v1", &updated, sizeof(updated)) != sizeof(updated)) {
        showStationPage(500, "网络设置保存失败，请重试。", nullptr, "", "network");
        return;
    }
    showStationPage(200, "网络设置已保存，设备即将重启。请在串口查看新的 Radio Web 地址。", nullptr, "", "network");
    rebootPending = true;
    rebootRequestedAt = millis();
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void saveWavSettings() {
    if (stationWeb.arg("token") != formToken) {
        showStationPage(403, "页面已过期，请重新操作。", nullptr, "", "wav");
        return;
    }
    const String value = stationWeb.arg("port");
    if (value.isEmpty() || value.length() > 5 || strspn(value.c_str(), "0123456789") != value.length()) {
        showStationPage(400, "请输入有效端口（0 至 65535）。", nullptr, "", "wav");
        return;
    }
    const long port = value.toInt();
    if (port > 65535 || port == 80) {
        showStationPage(400, "请选择 0 至 65535，80 端口用于网页管理。", nullptr, "", "wav");
        return;
    }
    if (stationStorage.putUShort("wav_port", uint16_t(port)) != sizeof(uint16_t)) {
        showStationPage(500, "WAV 端口保存失败。", nullptr, "", "wav");
        return;
    }
    Serial.printf("WAV HTTP: configured port changed to %ld; rebooting\r\n", port);
    showStationPage(200, "WAV 端口已保存，设备即将重启。", nullptr, "", "wav");
    rebootPending = true;
    rebootRequestedAt = millis();
}
#endif

static size_t findStation(const String &url) {
    size_t index = 0;
    while (index < stations.size() && stations[index].url != url) ++index;
    return index;
}

static void editStationDetails(bool saving) {
    if (stationWeb.arg("token") != formToken) {
        showStations(403, "页面已过期，请重新操作。");
        return;
    }
    const String originalUrl = stationWeb.arg(saving ? "original" : "url");
    const size_t index = findStation(originalUrl);
    if (index == stations.size()) {
        showStations(404, "该电台已被修改或删除，请返回列表。");
        return;
    }
    if (!saving) {
        showStationPage(200, "", &stations[index], originalUrl.c_str());
        return;
    }

    Station entered = {stationWeb.arg("url"), stationWeb.arg("name")};
    entered.url.trim();
    entered.name.trim();
    if (!validStationUrl(entered.url)) {
        showStationPage(400, "请输入有效的 HTTP 或 HTTPS 电台 URL。", &entered, originalUrl.c_str());
        return;
    }
    if (!validStationName(entered.name)) {
        showStationPage(400, "备注名最多 64 字节，且须为单行文字。", &entered, originalUrl.c_str());
        return;
    }
    const size_t matching = findStation(entered.url);
    if (matching != index && matching != stations.size()) {
        showStationPage(409, "该 URL 已用于另一条电台。", &entered, originalUrl.c_str());
        return;
    }
    if (entered.url != originalUrl || entered.name != stations[index].name) {
        auto updated = stations;
        updated[index] = entered;
        if (!saveStations(updated, stationIndex)) {
            showStationPage(500, "保存失败，请重试。", &entered, originalUrl.c_str());
            return;
        }
        stations.swap(updated);
        if (index == stationIndex && entered.url != originalUrl) changeStream();
    }
    stationWeb.sendHeader("Location", "/");
    stationWeb.send(303, "text/plain", "");
}

static void playStation() {
    if (stationWeb.arg("token") != formToken) {
        showStations(403, "页面已过期，请重新操作。");
        return;
    }
    const size_t index = findStation(stationWeb.arg("url"));
    if (index == stations.size()) {
        showStations(404, "该电台已不在列表中。");
        return;
    }
    if (!selectStation(index)) {
        showStations(500, "选台保存失败，请重试。");
        return;
    }
    stationWeb.sendHeader("Location", "/");
    stationWeb.send(303, "text/plain", "");
}

static void editStations(bool adding) {
    if (stationWeb.arg("token") != formToken) {
        showStations(403, "页面已过期，请重新操作。");
        return;
    }
    String url = stationWeb.arg("url");
    url.trim();
    const size_t index = findStation(url);

    if (adding && !validStationUrl(url)) {
        showStations(400, "请输入有效的 HTTP 或 HTTPS 电台 URL。");
        return;
    }
    String name;
    if (adding) {
        name = stationWeb.arg("name");
        name.trim();
        if (!validStationName(name)) {
            showStations(400, "备注名最多 64 字节，且须为单行文字。");
            return;
        }
    }
    if (adding && (index < stations.size() || stations.size() == MAX_STATIONS)) {
        showStations(409, index < stations.size() ? "该电台已存在。" : "电台列表已满，最多可保存 10 个。");
        return;
    }
    if (!adding && index == stations.size()) {
        showStations(404, "该电台已不在列表中。");
        return;
    }

    auto updated = stations;
    size_t selected = stationIndex;
    const bool change = adding ? stations.empty() : index == stationIndex;
    if (adding) {
        updated.push_back({std::move(url), std::move(name)});
    } else {
        updated.erase(updated.begin() + index);
        if (index < selected) --selected;
        if (selected >= updated.size()) selected = 0;
    }
    if (!saveStations(updated, selected)) {
        showStations(500, "保存失败，请重试。");
        return;
    }
    stations.swap(updated);
    stationIndex = selected;
    if (change) changeStream();
    stationWeb.sendHeader("Location", "/");
    stationWeb.send(303, "text/plain", "");
}

static void checkBootButton() {
    static int raw = HIGH;
    static int stable = HIGH;
    static uint32_t lastEdge = 0;
    const int level = digitalRead(RADIO_BOOT_PIN);
    if (level != raw) {
        raw = level;
        lastEdge = millis();
    }
    if (raw == stable || millis() - lastEdge < 35) return;
    stable = raw;
    if (stable != LOW || stations.size() < 2) return;

    const size_t next = (stationIndex + 1) % stations.size();
    if (!selectStation(next)) {
        Serial.println("Radio: could not save selected station");
    }
}

static bool connectNetwork() {
    const bool wired = path == NetworkPath::Ethernet;
    if (wired) {
        Serial.println(networkSettings.wired.fixed ? "W5500: checking link and static IP" : "W5500: checking link and DHCP");
        if (!startWired()) {
            Serial.println("W5500: initialization failed");
            return false;
        }
    } else {
        Serial.println("Wi-Fi: connecting");
        if (!WiFi.mode(WIFI_STA)) return false;
        WiFi.setSleep(false);  // Keep the Wi-Fi receiver awake during radio playback.
        if (networkSettings.wifi.fixed) {
            const auto &ip = networkSettings.wifi.values;
            if (!WiFi.config(IPAddress(ip[IP_ADDRESS]), IPAddress(ip[IP_GATEWAY]), IPAddress(ip[IP_SUBNET]),
                             IPAddress(ip[IP_DNS1]), IPAddress(ip[IP_DNS2] ? ip[IP_DNS2] : ip[IP_DNS1]))) {
                Serial.println("Wi-Fi: static IP configuration failed");
                return false;
            }
        }
        const char *password = networkSettings.passphrase;
        WiFi.setMinSecurity(*password ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN);
        WiFi.begin(networkSettings.ssid, *password ? password : nullptr);
    }

    const uint32_t started = millis();
    const uint32_t timeout = wired ? ETH_TIMEOUT_MS : WIFI_TIMEOUT_MS;
    while (!networkReady() && millis() - started < timeout) {
        feedWatchdog();
        checkBootButton();
        delay(10);
    }
    if (!networkReady()) {
        if (wired) {
            Serial.println("ERR W5500: no usable link/IPv4 address before timeout");
        } else {
            Serial.print("ERR Wi-Fi: no usable connection/IPv4 before timeout; status=");
            Serial.println(static_cast<int>(WiFi.status()));
        }
        return false;
    }

    const IPAddress ip = wired ? wiredIP() : WiFi.localIP();
    if (wired) failedWiredChecks = 0;
    Serial.print(wired ? "W5500 IP: " : "Wi-Fi IP: ");
    Serial.println(ip);
    stationWeb.begin();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    wavListenIp.store(static_cast<uint32_t>(ip));
    wavNetworkOnline.store(true);
    if (wavServicePort) {
        Serial.printf("WAV HTTP: network ready, endpoint http://%s:%u/airplay\r\n",
                      ip.toString().c_str(), unsigned(wavServicePort));
    }
#endif
    Serial.print("Radio Web: http://");
    Serial.println(ip);
    return true;
}

static bool openRadio() {
    Serial.println("Radio: opening configured stream");
    feedWatchdog();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    xSemaphoreTake(receiverMutex, portMAX_DELAY);
    pendingUrl = stations[stationIndex].url.c_str();
    xSemaphoreGive(receiverMutex);
    xSemaphoreTake(openComplete, portMAX_DELAY);
    const bool opened = openSucceeded;
    fillHighWater = 0;
    lastStreamActivity = millis();
#else
    const bool opened = radioAudio().connecttohost(stations[stationIndex].url.c_str());
#endif
    if (!opened) {
        Serial.println(path == NetworkPath::Ethernet
                           ? "ERR RADIO OPEN [W5500]: audio library could not open stream"
                           : "ERR RADIO OPEN [Wi-Fi]: audio library could not open stream");
        return false;
    }

    streamVerified = false;
    lastAudioProgress = millis();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    lastAudioStatus = lastAudioProgress;
    lastPcmFrames = pcmFramesProduced.load(std::memory_order_relaxed);
    pcmFramesAtLastReport = lastPcmFrames;
    chunkWaits.exchange(0, std::memory_order_relaxed);
#else
    lastAudioTime = radioAudio().getAudioCurrentTime();
    if (esp32RadioDecodedFrames != nullptr) lastDecodedFrames = esp32RadioDecodedFrames();
#endif
    return true;
}

static void switchNetwork() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (wavNetworkOnline.exchange(false) && wavServicePort) {
        Serial.println("WAV HTTP: network unavailable");
    }
#endif
    stopRadio();
    streamOpen = false;
    streamRetryPending = false;
    if (networkOnline) stationWeb.stop();
    networkOnline = false;
    if (path == NetworkPath::Ethernet) {
        stopWired();
        path = NetworkPath::WiFi;
    } else {
        WiFi.mode(WIFI_OFF);
        path = NetworkPath::Ethernet;
        retryStarted = millis();
        retryPending = true;
    }
}

static bool wiredInternetReachable() {
    // Wi-Fi is off on this path, so this HTTP request goes through W5500.
    feedWatchdog();
    WiFiClient client;
    HTTPClient probe;
    if (!probe.begin(client, "http://www.baidu.com/")) return false;
    probe.setConnectTimeout(2000);
    probe.setTimeout(2000);
    const int status = probe.GET();
    probe.end();
    Serial.print("W5500 internet probe: www.baidu.com -> ");
    Serial.println(status);
    return status >= 200 && status < 400;
}

static void streamFailed() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (wavPriority.load()) return;
#endif
    stopRadio();
    streamOpen = false;
    if (path == NetworkPath::Ethernet) {
        if (!networkReady()) {
            Serial.println("W5500: link or IP lost; switching to Wi-Fi");
            switchNetwork();
            return;
        }
        const bool internetReachable = wiredInternetReachable();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
        if (wavPriority.load()) return;
#endif
        if (internetReachable) {
            failedWiredChecks = 0;
            Serial.println("W5500: internet reachable; retrying radio over Ethernet");
        } else if (++failedWiredChecks >= 2) {
            Serial.println("W5500: two internet checks failed; switching to Wi-Fi");
            switchNetwork();
            return;
        } else {
            Serial.println("W5500: first internet check failed; keeping Ethernet for retry");
        }
    }
    // Keep the web page available when a station URL is unavailable.
    streamRetryStarted = millis();
    streamRetryPending = true;
}

void setup() {
    Serial.begin(115200);
    Serial.println("BOOT: setup entered");
#if ESP_ARDUINO_VERSION_MAJOR < 3
    if (esp32RadioAudioPatch4096 != nullptr) {
        Serial.print("BOOT: Audio patch ");
        Serial.println(esp32RadioAudioPatch4096());
    } else {
        Serial.println("WARN BOOT: Audio patch 4096 missing; using the installed audio library");
    }
#endif
    Serial.flush();
    pinMode(LED_PIN, OUTPUT);
    pinMode(RADIO_BOOT_PIN, INPUT_PULLUP);

#if ESP_ARDUINO_VERSION_MAJOR >= 3
    esp_task_wdt_config_t watchdog = {};
    watchdog.timeout_ms = 20000;
    watchdog.idle_core_mask = (1U << portNUM_PROCESSORS) - 1;
    watchdog.trigger_panic = true;
    if (esp_task_wdt_init(&watchdog) == ESP_ERR_INVALID_STATE) {
        esp_task_wdt_reconfigure(&watchdog);
    }
#else
    esp_task_wdt_init(20, true);
#endif
    watchdogRegistered = esp_task_wdt_status(NULL) == ESP_OK || esp_task_wdt_add(NULL) == ESP_OK;

    WiFi.persistent(false);
    WiFi.mode(WIFI_OFF);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    SPI.begin(W5500_SCK, W5500_MISO, W5500_MOSI);
#endif

    Serial.println("BOOT: creating audio player and installing I2S");
    Serial.flush();
    Audio &player = radioAudio();
    Serial.println("BOOT: audio player created");
#if ESP_ARDUINO_VERSION_MAJOR < 3
    // Configure the old Audio library before its first connecttohost().
    player.setBufsize(AUDIO_RAM_BUFFER_BYTES, -1);
#else
    player.setAudioTaskCore(DECODER_CORE);
#endif
    Serial.println("BOOT: configuring I2S pins");
    Serial.flush();
    if (!player.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT)) {
        Serial.println("ERR BOOT: I2S pin configuration failed");
    }
    player.setVolume(21);
    player.setConnectionTimeout(3000, 5000);

    Serial.println("BOOT: loading saved settings");
    Serial.flush();
    loadStations();
    loadNetworkSettings();
    formToken = String(esp_random(), HEX) + String(esp_random(), HEX);
    stationWeb.on("/", HTTP_GET, [] { showStations(200, ""); });
    stationWeb.on("/", HTTP_POST, [] {
        const String settings = stationWeb.arg("settings");
        if (settings == "network") saveNetworkSettings();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
        else if (settings == "wav") saveWavSettings();
#endif
        else showStations(400, "未知的设置项目。");
    });
    stationWeb.on("/add", HTTP_POST, [] { editStations(true); });
    stationWeb.on("/play", HTTP_POST, playStation);
    stationWeb.on("/edit", HTTP_POST, [] { editStationDetails(false); });
    stationWeb.on("/update", HTTP_POST, [] { editStationDetails(true); });
    stationWeb.on("/delete", HTTP_POST, [] { editStations(false); });
    stationWeb.on("/network", HTTP_GET, [] {
        stationWeb.sendHeader("Location", "/#network");
        stationWeb.send(303, "text/plain", "");
    });
    stationWeb.on("/network", HTTP_POST, saveNetworkSettings);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    stationWeb.on("/wav", HTTP_POST, saveWavSettings);
    receiverMutex = xSemaphoreCreateMutexStatic(&receiverMutexStorage);
    openComplete = xSemaphoreCreateBinaryStatic(&openCompleteStorage);
    if (xTaskCreatePinnedToCore(receiveAudio, "Radio RX", 8192, nullptr, 2, nullptr, RECEIVER_CORE) != pdPASS) {
        Serial.println("ERR BOOT: cannot start audio receiver task");
        for (;;) { feedWatchdog(); delay(100); }
    }
    Serial.printf("BOOT: WAV HTTP event diagnostics, configured port=%u (%s)\r\n",
                  unsigned(wavServicePort), wavServicePort ? "enabled" : "disabled");
    if (wavServicePort && xTaskCreatePinnedToCore(serveWav, "WAV HTTP", 6144, nullptr, 2, nullptr, RECEIVER_CORE) != pdPASS) {
        Serial.printf("ERR BOOT: cannot start WAV HTTP task, free heap=%u B\r\n", unsigned(ESP.getFreeHeap()));
    }
#endif
    Serial.println("BOOT: setup complete");
}

void loop() {
    feedWatchdog();
    if (rebootPending) {
        if (millis() - rebootRequestedAt >= 750) ESP.restart();
        delay(1);
        return;
    }
    checkBootButton();
    if (retryPending && millis() - retryStarted < RETRY_DELAY_MS) {
        delay(1);
        return;
    }
    retryPending = false;

    if (!networkOnline) {
        networkOnline = connectNetwork();
        if (!networkOnline) {
            switchNetwork();
            return;
        }
    }
    if (!networkReady()) {
        Serial.println(path == NetworkPath::Ethernet
                           ? "ERR NET [W5500]: link or IPv4 address lost"
                           : "ERR NET [Wi-Fi]: link or IPv4 address lost");
        switchNetwork();
        return;
    }

    // Give the decoder several passes between web polls and FreeRTOS yields.
    static uint32_t lastIoService = 0;
    if (millis() - lastIoService >= IO_SERVICE_INTERVAL_MS) {
        lastIoService = millis();
        stationWeb.handleClient();
        if (rebootPending) return;
        delay(1);
    }
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    static uint32_t seenWavEpoch = 0;
    const uint32_t currentWavEpoch = wavEpoch.load();
    if (currentWavEpoch != seenWavEpoch) {
        seenWavEpoch = currentWavEpoch;
        streamOpen = false;
        streamVerified = false;
        streamRetryPending = false;
    }
    if (wavPriority.load()) {
        delay(1);
        return;
    }
#endif
    if (stations.empty() ||
        (streamRetryPending && millis() - streamRetryStarted < RETRY_DELAY_MS)) {
        delay(1);
        return;
    }
    streamRetryPending = false;

    if (!streamOpen) {
        streamOpen = openRadio();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
        if (wavPriority.load() || wavEpoch.load() != seenWavEpoch) {
            if (!wavPriority.load() && streamOpen) stopRadio();
            streamOpen = false;
            return;
        }
#endif
        if (!streamOpen) {
            streamFailed();
            return;
        }
    }

#if ESP_ARDUINO_VERSION_MAJOR < 3
    Audio &player = radioAudio();
    player.loop();
#endif
    const uint32_t now = millis();
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    // In ESP32-audioI2S 3.2.1, the playback clock only advances for files.
    const uint32_t pcmFrames = pcmFramesProduced.load(std::memory_order_relaxed);
    const bool madeProgress = pcmFrames != lastPcmFrames;
    lastPcmFrames = pcmFrames;
#else
    const uint32_t audioTime = player.getAudioCurrentTime();
    bool madeProgress = audioTime != lastAudioTime;
    lastAudioTime = audioTime;
    if (esp32RadioDecodedFrames != nullptr) {
        const uint32_t decodedFrames = esp32RadioDecodedFrames();
        madeProgress = decodedFrames != lastDecodedFrames;
        lastDecodedFrames = decodedFrames;
    }
#endif
    if (madeProgress) {
        lastAudioProgress = now;
        if (!streamVerified) {
            streamVerified = true;
            failedWiredChecks = 0;
            Serial.println(path == NetworkPath::Ethernet ? "Radio: playing via W5500" : "Radio: playing via Wi-Fi");
        }
    }
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    const bool running = receiverRunning.load();
    const uint32_t filled = receivedBufferBytes.load();
    // A slowly filling ring is healthy even if no PCM has been emitted yet.
    if (madeProgress || filled > fillHighWater) {
        lastStreamActivity = now;
        fillHighWater = filled;
    }
    const bool timedOut = now - lastStreamActivity >= STREAM_TIMEOUT_MS;
#else
    const bool running = player.isRunning();
    const uint32_t filled = player.inBufferFilled();
    const bool timedOut = now - lastAudioProgress >= STREAM_TIMEOUT_MS;
#endif
    const uint32_t stalledFor = now - lastAudioProgress;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    const uint32_t reportInterval = now - lastAudioStatus;
    if (reportInterval >= AUDIO_STATUS_INTERVAL_MS) {
        const uint32_t waits = chunkWaits.exchange(0, std::memory_order_relaxed);
        char status[160];
        snprintf(status, sizeof(status),
                 "Radio [%s]: buffer=%lu/%lu B, pcm=%lu frames/%lu ms, chunk_waits=%lu, idle=%lu ms\n",
                 path == NetworkPath::Ethernet ? "W5500" : "Wi-Fi",
                 static_cast<unsigned long>(filled),
                 static_cast<unsigned long>(receiverCapacity.load()),
                 static_cast<unsigned long>(pcmFrames - pcmFramesAtLastReport),
                 static_cast<unsigned long>(reportInterval), static_cast<unsigned long>(waits),
                 static_cast<unsigned long>(stalledFor));
        Serial.print(status);
        pcmFramesAtLastReport = pcmFrames;
        lastAudioStatus = now;
    }
#endif
    if (!running || timedOut) {
        const unsigned long buffered = filled;
        const char *reason = !running ? "audio library stopped the stream" :
                             !streamVerified ? "no first decoded audio" :
                             "decoded audio stopped advancing";
        Serial.print(path == NetworkPath::Ethernet ? "ERR RADIO [W5500]: " : "ERR RADIO [Wi-Fi]: ");
        Serial.print(reason);
        Serial.print("; no progress=");
        Serial.print(stalledFor);
        Serial.print(" ms, buffer=");
        Serial.print(buffered);
        Serial.print(" B, heap=");
        Serial.print(ESP.getFreeHeap());
        Serial.println(" B");
        streamFailed();
        return;
    }

    ledLight = !ledLight;
    digitalWrite(LED_PIN, ledLight);
}

// optional
#if ESP_ARDUINO_VERSION_MAJOR >= 3
void audio_process_i2s(int16_t *, uint16_t validSamples, uint8_t, uint8_t, bool *continueI2S) {
    *continueI2S = true;
    pcmFramesProduced.fetch_add(validSamples, std::memory_order_relaxed);
}
#endif

void audio_info(const char *info){
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    if (info && strcmp(info, "webstream chunked: not enough bytes available for skipCRLF") == 0) {
        chunkWaits.fetch_add(1, std::memory_order_relaxed);
        return;
    }
#endif
    Serial.print("info        "); Serial.println(info);
}
void audio_id3data(const char *info){  //id3 metadata
    Serial.print("id3data     ");Serial.println(info);
}
void audio_eof_mp3(const char *info){  //end of file
    Serial.print("eof_mp3     ");Serial.println(info);
}
void audio_showstation(const char *info){
    Serial.print("station     ");Serial.println(info);
}
void audio_showstreamtitle(const char *info){
    Serial.print("streamtitle ");Serial.println(info);
}
void audio_bitrate(const char *info){
    Serial.print("bitrate     ");Serial.println(info);
}
void audio_commercial(const char *info){  //duration in sec
    Serial.print("commercial  ");Serial.println(info);
}
void audio_icyurl(const char *info){  //homepage
    Serial.print("icyurl      ");Serial.println(info);
}
void audio_lasthost(const char *info){  //stream URL played
    Serial.print("lasthost    ");Serial.println(info);
}
void audio_eof_speech(const char *info){
    Serial.print("eof_speech  ");Serial.println(info);
}

// Update: 2026-12-06 16:33:33 +0800
