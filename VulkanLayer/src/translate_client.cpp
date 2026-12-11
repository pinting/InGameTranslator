#include "translate_client.h"
#include "http_client.h"
#include "logger.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <ctime>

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

    bool ParseBool(bool& out) {
        SkipWs();
        if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; out = true; return true; }
        if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; out = false; return true; }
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

float ParseHeaderFloat(const std::unordered_map<std::string, std::string>& hdrs, const char* key) {
    auto it = hdrs.find(key);
    if (it == hdrs.end()) return 0.0f;
    try {
        return std::stof(it->second);
    } catch (...) {
        return 0.0f;
    }
}

} // namespace

bool ParseTranslationJson(
    const std::string& json_text,
    std::vector<TranslationEntry>& out_entries,
    std::string& out_error) {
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
                } else if (key == "id") {
                    double v = 0.0;
                    if (!cur.ParseNumber(v)) { out_error = "Invalid 'id'"; return false; }
                    entry.id = static_cast<int>(std::lround(v));
                } else if (key == "is_new") {
                    if (!cur.ParseBool(entry.is_new)) { out_error = "Invalid 'is_new'"; return false; }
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

std::string TranslateClient::NowTimeString() {
    std::time_t now = std::time(nullptr);
    struct tm tm_now {};
#ifdef _WIN32
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm_now);
    return std::string(buf);
}

std::string TranslateClient::NormalizeForDedup(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool last_space = true;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c >= 0x80) {
            out.push_back(static_cast<char>(c < 0x80 ? std::tolower(c) : c));
            last_space = false;
        } else if (!last_space) {
            out.push_back(' ');
            last_space = true;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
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
        pending_reset_ = false;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool TranslateClient::IsBusy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return in_flight_ || has_pending_request_;
}

void TranslateClient::SubmitScreenshot(std::vector<uint8_t> bmp_bytes) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            running_ = true;
            worker_ = std::thread(&TranslateClient::WorkerLoop, this);
        }
        pending_.payload = std::move(bmp_bytes);
        pending_.is_raw_bgr = false;
        pending_.raw_width = 0;
        pending_.raw_height = 0;
        pending_.coord_scale_x = 1.0f;
        pending_.coord_scale_y = 1.0f;
        has_pending_request_ = true;
        status_ = ClientStatus::InProgress;
        last_error_.clear();
    }
    cv_.notify_one();
}

void TranslateClient::SubmitRawFrame(
    std::vector<uint8_t> bgr24_bytes,
    uint32_t width,
    uint32_t height,
    float coord_scale_x,
    float coord_scale_y) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            running_ = true;
            worker_ = std::thread(&TranslateClient::WorkerLoop, this);
        }
        pending_.payload = std::move(bgr24_bytes);
        pending_.is_raw_bgr = true;
        pending_.raw_width = width;
        pending_.raw_height = height;
        pending_.coord_scale_x = (coord_scale_x > 0.0f) ? coord_scale_x : 1.0f;
        pending_.coord_scale_y = (coord_scale_y > 0.0f) ? coord_scale_y : 1.0f;
        has_pending_request_ = true;
        status_ = ClientStatus::InProgress;
        last_error_.clear();
    }
    cv_.notify_one();
}

void TranslateClient::ClearEntries() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        feed_.clear();
        recent_norms_.clear();
        ++feed_revision_;
        last_error_.clear();
        pending_reset_ = true;
        if (!has_pending_request_ && !in_flight_) {
            status_ = ClientStatus::Ready;
        }
    }
    cv_.notify_one();
}

ClientSnapshot TranslateClient::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ClientSnapshot snap;
    snap.status = status_;
    snap.entries = entries_;
    snap.feed.assign(feed_.begin(), feed_.end());
    snap.feed_revision = feed_revision_;
    snap.last_error = last_error_;
    snap.last_ocr_ms = last_ocr_ms_;
    snap.last_translate_ms = last_translate_ms_;
    snap.last_total_ms = last_total_ms_;
    snap.engine_name = engine_name_;
    return snap;
}

void TranslateClient::WorkerLoop() {
    while (true) {
        PendingRequest req;
        bool do_reset = false;
        bool do_req = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return !running_ || has_pending_request_ || pending_reset_; });
            if (!running_) break;
            if (pending_reset_) {
                do_reset = true;
                pending_reset_ = false;
            }
            if (has_pending_request_) {
                req = std::move(pending_);
                has_pending_request_ = false;
                do_req = true;
                in_flight_ = true;
                status_ = ClientStatus::InProgress;
            }
        }

        if (do_reset) {
            std::vector<uint8_t> empty;
            HttpPostBinary(cfg_.server_host, cfg_.server_port, "/reset", empty, "text/plain", 3000);
        }

        if (!do_req) continue;

        HttpHeaderList headers;
        std::string content_type = "image/bmp";
        if (req.is_raw_bgr) {
            content_type = "application/octet-stream";
            headers.emplace_back("X-Image-Width", std::to_string(req.raw_width));
            headers.emplace_back("X-Image-Height", std::to_string(req.raw_height));
            headers.emplace_back("X-Image-Format", "bgr24");
        }

        IGT_LOG_DEBUG("POST %zu bytes (%s) -> http://%s:%u/",
                      req.payload.size(), content_type.c_str(),
                      cfg_.server_host.c_str(), cfg_.server_port);

        HttpResponse resp = HttpPostBinary(
            cfg_.server_host,
            cfg_.server_port,
            "/",
            req.payload,
            content_type,
            cfg_.request_timeout_ms,
            headers);

        if (!resp.ok) {
            IGT_LOG_ERROR("Translation request failed: %s", resp.error.c_str());
            std::lock_guard<std::mutex> lock(mutex_);
            in_flight_ = false;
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
            in_flight_ = false;
            if (!has_pending_request_) {
                status_ = ClientStatus::Error;
                last_error_ = parse_err;
            }
            continue;
        }

        if (req.coord_scale_x != 1.0f || req.coord_scale_y != 1.0f) {
            for (auto& e : parsed) {
                e.x = static_cast<int>(std::lround(static_cast<float>(e.x) * req.coord_scale_x));
                e.y = static_cast<int>(std::lround(static_cast<float>(e.y) * req.coord_scale_y));
                e.w *= req.coord_scale_x;
                e.h *= req.coord_scale_y;
            }
        }

        float ocr_ms = ParseHeaderFloat(resp.headers, "x-igt-ocr-ms");
        float tr_ms = ParseHeaderFloat(resp.headers, "x-igt-translate-ms");
        float tot_ms = ParseHeaderFloat(resp.headers, "x-igt-total-ms");
        std::string eng;
        auto eng_it = resp.headers.find("x-igt-engine");
        if (eng_it != resp.headers.end()) eng = eng_it->second;

        std::string ts = NowTimeString();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            in_flight_ = false;
            last_ocr_ms_ = ocr_ms;
            last_translate_ms_ = tr_ms;
            last_total_ms_ = tot_ms;
            if (!eng.empty()) engine_name_ = eng;

            if (!has_pending_request_) {
                entries_ = parsed;
                last_error_.clear();

                // Append genuinely new entries to the scrolling ImGui feed
                bool appended_any = false;
                for (const auto& e : parsed) {
                    if (!e.is_new) continue;
                    std::string norm = NormalizeForDedup(e.message.empty() ? e.translation : e.message);
                    if (norm.empty()) continue;
                    if (std::find(recent_norms_.begin(), recent_norms_.end(), norm) != recent_norms_.end()) {
                        continue;
                    }
                    recent_norms_.push_back(norm);
                    while (recent_norms_.size() > 64) recent_norms_.pop_front();

                    FeedItem item;
                    item.seq = next_seq_++;
                    item.timestamp = ts;
                    item.message = e.message;
                    item.translation = e.translation.empty() ? e.message : e.translation;
                    feed_.push_back(std::move(item));
                    while (static_cast<int>(feed_.size()) > cfg_.feed_max_items) {
                        feed_.pop_front();
                    }
                    appended_any = true;
                }
                if (appended_any) {
                    ++feed_revision_;
                }

                status_ = (!entries_.empty() || !feed_.empty()) ? ClientStatus::Done : ClientStatus::Ready;
            }
        }
    }
}

} // namespace igt
