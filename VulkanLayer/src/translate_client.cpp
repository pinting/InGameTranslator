#include "translate_client.h"
#include "http_client.h"
#include "logger.h"

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace igt {

namespace {

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class JsonCursor {
public:
    explicit JsonCursor(const std::string& src) : s_(src) {}

    void SkipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
    }

    bool Eof() const { return pos_ >= s_.size(); }
    char Peek() const { return pos_ < s_.size() ? s_[pos_] : '\0'; }
    char Get() { return pos_ < s_.size() ? s_[pos_++] : '\0'; }

    bool Consume(char expected) {
        SkipWs();
        if (Peek() == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool ParseString(std::string& out) {
        SkipWs();
        if (Get() != '"') return false;
        out.clear();
        while (!Eof()) {
            char c = Get();
            if (c == '"') return true;
            if (c == '\\') {
                if (Eof()) return false;
                char esc = Get();
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return false;
                        // Handle UTF-16 surrogate pairs
                        if (cp >= 0xD800u && cp <= 0xDBFFu &&
                            pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            size_t saved = pos_;
                            pos_ += 2;
                            uint32_t low = 0;
                            if (ParseHex4(low) && low >= 0xDC00u && low <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            } else {
                                pos_ = saved;
                            }
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseNumber(double& out) {
        SkipWs();
        if (Eof()) return false;
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        out = std::strtod(start, &end);
        if (end == start || !std::isfinite(out)) return false;
        pos_ = static_cast<size_t>(end - s_.c_str());
        return true;
    }

    bool SkipValue(int depth = 0) {
        if (depth > 32) return false;
        SkipWs();
        char c = Peek();
        if (c == '"') {
            std::string dummy;
            return ParseString(dummy);
        }
        if (c == '{') {
            Get();
            SkipWs();
            if (Peek() == '}') { Get(); return true; }
            while (true) {
                std::string k;
                if (!ParseString(k)) return false;
                if (!Consume(':')) return false;
                if (!SkipValue(depth + 1)) return false;
                SkipWs();
                if (Peek() == ',') { Get(); continue; }
                return Consume('}');
            }
        }
        if (c == '[') {
            Get();
            SkipWs();
            if (Peek() == ']') { Get(); return true; }
            while (true) {
                if (!SkipValue(depth + 1)) return false;
                SkipWs();
                if (Peek() == ',') { Get(); continue; }
                return Consume(']');
            }
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) { pos_ += 4; return true; }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) { pos_ += 5; return true; }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return true; }
        double num = 0.0;
        return ParseNumber(num);
    }

private:
    const std::string& s_;
    size_t pos_ = 0;
};

} // namespace

bool ParseTranslationJson(const std::string& json_text, std::vector<TranslationEntry>& out_entries, std::string& out_error) {
    out_entries.clear();
    out_error.clear();

    JsonCursor cur(json_text);
    if (!cur.Consume('[')) {
        out_error = "Expected JSON array '['";
        return false;
    }
    cur.SkipWs();
    if (cur.Peek() == ']') {
        cur.Get();
        return true;
    }

    while (true) {
        if (!cur.Consume('{')) {
            out_error = "Expected object '{' inside array";
            return false;
        }
        TranslationEntry entry;
        bool has_x = false, has_y = false, has_w = false, has_h = false;

        cur.SkipWs();
        if (cur.Peek() != '}') {
            while (true) {
                std::string key;
                if (!cur.ParseString(key)) {
                    out_error = "Expected string key in object";
                    return false;
                }
                if (!cur.Consume(':')) {
                    out_error = "Expected ':' after key";
                    return false;
                }

                if (key == "x") {
                    double v = 0.0;
                    if (!cur.ParseNumber(v)) { out_error = "Invalid 'x'"; return false; }
                    entry.x = static_cast<int>(std::lround(v));
                    has_x = true;
                } else if (key == "y") {
                    double v = 0.0;
                    if (!cur.ParseNumber(v)) { out_error = "Invalid 'y'"; return false; }
                    entry.y = static_cast<int>(std::lround(v));
                    has_y = true;
                } else if (key == "w") {
                    double v = 0.0;
                    if (!cur.ParseNumber(v)) { out_error = "Invalid 'w'"; return false; }
                    entry.w = static_cast<float>(v);
                    has_w = true;
                } else if (key == "h") {
                    double v = 0.0;
                    if (!cur.ParseNumber(v)) { out_error = "Invalid 'h'"; return false; }
                    entry.h = static_cast<float>(v);
                    has_h = true;
                } else if (key == "message") {
                    cur.SkipWs();
                    if (cur.Peek() == 'n') {
                        if (!cur.SkipValue()) return false;
                        entry.message.clear();
                    } else if (!cur.ParseString(entry.message)) {
                        out_error = "Invalid 'message'";
                        return false;
                    }
                } else if (key == "translation") {
                    cur.SkipWs();
                    if (cur.Peek() == 'n') {
                        if (!cur.SkipValue()) return false;
                        entry.translation.clear();
                    } else if (!cur.ParseString(entry.translation)) {
                        out_error = "Invalid 'translation'";
                        return false;
                    }
                } else {
                    if (!cur.SkipValue()) {
                        out_error = "Failed to skip unknown field '" + key + "'";
                        return false;
                    }
                }

                cur.SkipWs();
                if (cur.Peek() == ',') {
                    cur.Get();
                    continue;
                }
                if (!cur.Consume('}')) {
                    out_error = "Expected '}' at end of object";
                    return false;
                }
                break;
            }
        } else {
            cur.Get();
        }

        if (has_x && has_y && has_w && has_h && (!entry.message.empty() || !entry.translation.empty())) {
            out_entries.push_back(std::move(entry));
        }

        cur.SkipWs();
        if (cur.Peek() == ',') {
            cur.Get();
            continue;
        }
        if (!cur.Consume(']')) {
            out_error = "Expected ']' at end of array";
            return false;
        }
        break;
    }

    return true;
}

TranslateClient::TranslateClient(const Config& cfg) : cfg_(cfg) {}

TranslateClient::~TranslateClient() {
    Stop();
}

void TranslateClient::Start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    running_ = true;
    worker_ = std::thread(&TranslateClient::WorkerLoop, this);
}

void TranslateClient::Stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        running_ = false;
        has_pending_request_ = false;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void TranslateClient::SubmitScreenshot(std::vector<uint8_t> bmp_bytes) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            running_ = true;
            worker_ = std::thread(&TranslateClient::WorkerLoop, this);
        }
        pending_payload_ = std::move(bmp_bytes);
        has_pending_request_ = true;
        status_ = ClientStatus::InProgress;
        last_error_.clear();
    }
    cv_.notify_one();
}

void TranslateClient::ClearEntries() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    last_error_.clear();
    if (!has_pending_request_ && status_ != ClientStatus::InProgress) {
        status_ = ClientStatus::Ready;
    } else if (status_ == ClientStatus::Done || status_ == ClientStatus::Error) {
        status_ = ClientStatus::Ready;
    }
}

ClientSnapshot TranslateClient::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ClientSnapshot{status_, entries_, last_error_};
}

void TranslateClient::WorkerLoop() {
    while (true) {
        std::vector<uint8_t> payload;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return !running_ || has_pending_request_; });
            if (!running_) break;
            payload = std::move(pending_payload_);
            has_pending_request_ = false;
            status_ = ClientStatus::InProgress;
        }

        IGT_LOG_INFO("Sending %zu-byte screenshot to http://%s:%u/",
                     payload.size(), cfg_.server_host.c_str(), cfg_.server_port);

        HttpResponse resp = HttpPostBinary(
            cfg_.server_host,
            cfg_.server_port,
            "/",
            payload,
            "image/bmp",
            cfg_.request_timeout_ms);

        if (!resp.ok) {
            IGT_LOG_ERROR("Translation request failed: %s", resp.error.c_str());
            std::lock_guard<std::mutex> lock(mutex_);
            if (!has_pending_request_) {
                status_ = ClientStatus::Error;
                last_error_ = resp.error;
            }
            continue;
        }

        std::vector<TranslationEntry> parsed;
        std::string parse_err;
        if (!ParseTranslationJson(resp.body, parsed, parse_err)) {
            IGT_LOG_ERROR("Failed to parse server JSON: %s (body: %.200s)",
                          parse_err.c_str(), resp.body.c_str());
            std::lock_guard<std::mutex> lock(mutex_);
            if (!has_pending_request_) {
                status_ = ClientStatus::Error;
                last_error_ = parse_err;
            }
            continue;
        }

        IGT_LOG_INFO("Received %zu translation entries from server", parsed.size());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!has_pending_request_) {
                entries_ = std::move(parsed);
                last_error_.clear();
                status_ = entries_.empty() ? ClientStatus::Ready : ClientStatus::Done;
            }
        }
    }
}

} // namespace igt
