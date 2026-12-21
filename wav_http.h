#pragma once

#include <Arduino.h>
#include <NetworkClient.h>
#include <ctype.h>
#include <algorithm>
#include <atomic>

// Read one HTTP request body, without allocating memory proportional to its size.
class WavHttpReader {
public:
    explicit WavHttpReader(NetworkClient &client, const std::atomic<bool> &online)
        : client(client), online(online) {}

    bool readRequest() {
        char line[512];
        if (!readLine(line, sizeof(line))) return fail("incomplete HTTP request line");

        size_t total = strlen(line);
        char *save = nullptr;
        const char *method = strtok_r(line, " ", &save);
        const char *path = strtok_r(nullptr, " ", &save);
        const char *version = strtok_r(nullptr, " ", &save);
        if (!method || !path || !version || strtok_r(nullptr, " ", &save)) return fail("invalid HTTP request line");
        if (!strcmp(method, "POST")) requestMethod = "POST";
        else if (!strcmp(method, "PUT")) requestMethod = "PUT";
        else return fail("expected POST or PUT");
        if (!strcmp(path, "/airplay")) requestPath = "/airplay";
        else return fail("expected /airplay");
        if (strcmp(version, "HTTP/1.1") && strcmp(version, "HTTP/1.0")) return fail("unsupported HTTP version");

        bool hasLength = false;
        while (readLine(line, sizeof(line))) {
            total += strlen(line) + 2;
            if (total > 4096) return fail("HTTP headers too large");
            if (!*line) {
                if (chunked && hasLength) return fail("both chunked and Content-Length specified");
                if (hasLength && !remaining) return fail("empty HTTP body");
                return true;
            }
            char *value = strchr(line, ':');
            if (!value) return fail("invalid HTTP header");
            *value++ = '\0';
            while (*value == ' ' || *value == '\t') ++value;
            char *end = value + strlen(value);
            while (end > value && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
            if (!strcasecmp(line, "Content-Length")) {
                uint64_t length;
                if (hasLength || !parseNumber(value, 10, length)) return fail("invalid Content-Length");
                hasLength = true;
                remaining = length;
            } else if (!strcasecmp(line, "Transfer-Encoding")) {
                if (chunked || strcasecmp(value, "chunked")) return fail("unsupported Transfer-Encoding");
                chunked = true;
            } else if (!strcasecmp(line, "Expect")) {
                if (strcasecmp(value, "100-continue")) return fail("unsupported Expect header");
                expectContinue = true;
            }
            lengthKnown = hasLength;
        }
        return fail("incomplete HTTP headers");
    }

    bool expectContinue = false;
    const char *requestMethod = "";
    const char *requestPath = "";
    const char *errorMessage() const { return error; }
    const char *framing() const { return chunked ? "chunked" : lengthKnown ? "Content-Length" : "connection close"; }

    // Positive: bytes received, zero: end of body, negative: timeout or bad framing.
    int read(uint8_t *output, size_t size) {
        if (!online.load()) return bodyFailure("network offline");
        if (!size || finished) return 0;
        if (chunked) {
            if (!remaining) {
                if (needCRLF) {
                    if (rawByte() != '\r' || rawByte() != '\n') return bodyFailure("missing HTTP chunk CRLF");
                }
                char line[96];
                if (!readLine(line, sizeof(line))) return bodyFailure("incomplete HTTP chunk header");
                char *extension = strchr(line, ';');
                if (extension) *extension = '\0';
                if (!parseNumber(line, 16, remaining)) return bodyFailure("invalid HTTP chunk size");
                if (!remaining) {
                    // The final chunk is followed by an optional trailer section.
                    size_t total = 0;
                    do {
                        if (!readLine(line, sizeof(line))) return bodyFailure("incomplete HTTP chunk trailer");
                        total += strlen(line) + 2;
                        if (total > 4096) return bodyFailure("HTTP chunk trailers too large");
                    } while (*line);
                    finished = true;
                    return 0;
                }
                needCRLF = true;
            }
        } else if (lengthKnown && !remaining) {
            finished = true;
            return 0;
        }

        if (chunked || lengthKnown) size = static_cast<size_t>(std::min<uint64_t>(size, remaining));
        const uint32_t start = millis();
        while (online.load()) {
            const int available = client.available();
            if (available > 0) {
                const int count = client.read(output, std::min<size_t>(size, available));
                if (count > 0) {
                    if (chunked || lengthKnown) remaining -= count;
                    return count;
                }
            }
            if (!client.connected()) return !chunked && !lengthKnown ? 0 : bodyFailure("peer disconnected before body ended");
            if (millis() - start >= timeoutMs) return bodyFailure("HTTP body receive timeout");
            vTaskDelay(1);
        }
        return bodyFailure("network offline");
    }

    bool readAll(uint8_t *output, size_t size) {
        while (size) {
            int count = read(output, size);
            if (count <= 0) return false;
            output += count;
            size -= count;
        }
        return true;
    }

private:
    NetworkClient &client;
    const std::atomic<bool> &online;
    static constexpr uint32_t timeoutMs = 5000;
    uint64_t remaining = 0;
    bool chunked = false;
    bool lengthKnown = false;
    bool needCRLF = false;
    bool finished = false;
    const char *error = nullptr;

    bool fail(const char *reason) {
        error = reason;
        return false;
    }

    int bodyFailure(const char *reason) {
        error = reason;
        return -1;
    }

    static bool parseNumber(const char *text, unsigned base, uint64_t &value) {
        if (!*text) return false;
        value = 0;
        for (; *text; ++text) {
            const unsigned char c = *text;
            unsigned digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return false;
            if (digit >= base || value > (UINT64_MAX - digit) / base) return false;
            value = value * base + digit;
        }
        return true;
    }

    int rawByte() {
        const uint32_t start = millis();
        while (online.load()) {
            if (client.available()) {
                int c = client.read();
                if (c >= 0) return c;
            }
            if (!client.connected() || millis() - start >= timeoutMs) break;
            vTaskDelay(1);
        }
        return -1;
    }

    bool readLine(char *line, size_t capacity) {
        size_t used = 0;
        const uint32_t start = millis();
        while (millis() - start < timeoutMs) {
            int c = rawByte();
            if (c < 0) return false;
            if (c == '\r') {
                if (rawByte() != '\n') return false;
                line[used] = '\0';
                return true;
            }
            if (c < 32 && c != '\t') return false;
            if (used + 1 >= capacity) return false;
            line[used++] = char(c);
        }
        return false;
    }
};

struct WavFormat {
    uint32_t sampleRate = 0;
    uint16_t channels = 0;
    uint32_t dataSize = 0;
};

inline uint16_t wavLE16(const uint8_t *p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

inline uint32_t wavLE32(const uint8_t *p) {
    return uint32_t(wavLE16(p)) | (uint32_t(wavLE16(p + 2)) << 16);
}

inline bool readWavFormat(WavHttpReader &body, WavFormat &format) {
    uint8_t buffer[64];
    if (!body.readAll(buffer, 12) || memcmp(buffer, "RIFF", 4) || memcmp(buffer + 8, "WAVE", 4)) return false;
    bool haveFormat = false;
    size_t metadataBytes = 0;
    while (metadataBytes < 64 * 1024) {
        if (!body.readAll(buffer, 8)) return false;
        const uint32_t size = wavLE32(buffer + 4);
        if (!memcmp(buffer, "data", 4)) {
            if (!haveFormat) return false;
            format.dataSize = size;
            return size == UINT32_MAX || (size > 0 && size % (2 * format.channels) == 0);
        }
        const uint64_t padded = uint64_t(size) + (size & 1);
        if (padded > 64 * 1024 - metadataBytes) return false;
        metadataBytes += padded + 8;
        size_t unread = static_cast<size_t>(padded);
        if (!memcmp(buffer, "fmt ", 4)) {
            if (haveFormat || size < 16 || !body.readAll(buffer, 16)) return false;
            unread -= 16;
            format.channels = wavLE16(buffer + 2);
            format.sampleRate = wavLE32(buffer + 4);
            if (wavLE16(buffer) != 1 || wavLE16(buffer + 14) != 16 ||
                (format.channels != 1 && format.channels != 2) ||
                format.sampleRate < 8000 || format.sampleRate > 48000 ||
                wavLE16(buffer + 12) != 2 * format.channels ||
                wavLE32(buffer + 8) != format.sampleRate * format.channels * 2) return false;
            haveFormat = true;
        }
        while (unread) {
            const size_t count = std::min(unread, sizeof(buffer));
            if (!body.readAll(buffer, count)) return false;
            unread -= count;
        }
    }
    return false;
}
