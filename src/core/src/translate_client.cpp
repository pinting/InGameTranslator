#include "translate_client.h"

#include "http_client.h"
#include "logger.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <unordered_map>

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

// Parses an optional string field ("null" maps to an empty string).
bool ParseOptionalString(JsonCursor& cur, std::string& out) {
    cur.SkipWs();
    if (cur.Peek() == 'n') {
        out.clear();
        return cur.SkipValue();
    }
    return cur.ParseString(out);
}

std::string NowTimeString() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
#ifdef _WIN32
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm_now);
    return buf;
}

// Lower-cased alphanumerics separated by single spaces; used to deduplicate the feed.
std::string NormalizeForDedup(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c >= 0x80) {
            out.push_back(static_cast<char>(c < 0x80 ? std::tolower(c) : c));
        } else if (!out.empty() && out.back() != ' ') {
            out.push_back(' ');
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void WriteFile(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream ofs(path, std::ios::binary);
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

} // namespace

bool ParseTranslationJson(const std::string& json_text, std::vector<TranslationEntry>& out, std::string& error) {
    out.clear();
    error.clear();

    JsonCursor cur(json_text);
    if (!cur.Consume('[')) return error = "Expected JSON array", false;
    if (cur.Consume(']')) return true;

    do {
        if (!cur.Consume('{')) return error = "Expected object inside array", false;
        TranslationEntry entry;
        int geometry_fields = 0;

        if (!cur.Consume('}')) {
            do {
                std::string key;
                if (!cur.ParseString(key) || !cur.Consume(':')) return error = "Malformed object key", false;

                double num = 0.0;
                bool ok = true;
                if (key == "x" || key == "y" || key == "w" || key == "h" || key == "id") {
                    ok = cur.ParseNumber(num);
                    if (key == "x") entry.x = static_cast<int>(std::lround(num));
                    if (key == "y") entry.y = static_cast<int>(std::lround(num));
                    if (key == "w") entry.w = static_cast<float>(num);
                    if (key == "h") entry.h = static_cast<float>(num);
                    if (key == "id") entry.id = static_cast<int>(std::lround(num));
                    if (key != "id") ++geometry_fields;
                } else if (key == "is_new") {
                    ok = cur.ParseBool(entry.is_new);
                } else if (key == "message") {
                    ok = ParseOptionalString(cur, entry.message);
                } else if (key == "translation") {
                    ok = ParseOptionalString(cur, entry.translation);
                } else {
                    ok = cur.SkipValue();
                }
                if (!ok) return error = "Invalid value for '" + key + "'", false;
            } while (cur.Consume(','));
            if (!cur.Consume('}')) return error = "Expected '}' at end of object", false;
        }

        if (geometry_fields == 4 && (!entry.message.empty() || !entry.translation.empty())) {
            out.push_back(std::move(entry));
        }
    } while (cur.Consume(','));

    if (!cur.Consume(']')) return error = "Expected ']' at end of array", false;
    return true;
}

// ---------------------------------------------------------------------------------------------

TranslateClient::TranslateClient(const Config& cfg) : cfg_(cfg) {
    worker_ = std::thread(&TranslateClient::WorkerLoop, this);
}

TranslateClient::~TranslateClient() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void TranslateClient::SubmitFrame(CapturedFrame frame) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_ = std::move(frame);
    }
    cv_.notify_one();
}

bool TranslateClient::IsBusy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return in_flight_ || pending_.has_value();
}

void TranslateClient::Clear() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        feed_.clear();
        recent_norms_.clear();
        last_error_.clear();
        ++feed_revision_;
        reset_requested_ = true;
        clear_diff_ = true;
        if (!in_flight_) status_ = ClientStatus::Ready;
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
    snap.frames_skipped = frames_skipped_;
    snap.last_error = last_error_;
    snap.last_ocr_ms = last_ocr_ms_;
    snap.last_translate_ms = last_translate_ms_;
    snap.last_total_ms = last_total_ms_;
    snap.engine_name = engine_name_;
    return snap;
}

void TranslateClient::WorkerLoop() {
    for (;;) {
        std::optional<CapturedFrame> frame;
        bool do_reset = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || pending_ || reset_requested_; });
            if (!running_) return;
            std::swap(do_reset, reset_requested_);
            if (clear_diff_) {
                last_grid_.reset();
                clear_diff_ = false;
            }
            if (pending_) {
                frame = std::move(pending_);
                pending_.reset();
                in_flight_ = true;
            }
        }

        if (do_reset) {
            HttpPost(cfg_.server_host, cfg_.server_port, "/reset", {}, "text/plain", 3000);
        }
        if (frame) Process(*frame);

        std::lock_guard<std::mutex> lock(mutex_);
        in_flight_ = false;
    }
}

void TranslateClient::Process(CapturedFrame& frame) {
    const FrameDiffGrid grid =
        ComputeFrameDiffGrid(frame.pixels.data(), frame.width, frame.height, frame.row_pitch, frame.format);
    if (!frame.forced && last_grid_ && cfg_.diff_threshold > 0.0f) {
        const float diff = ComputeFrameGridDiff(grid, *last_grid_);
        if (diff < cfg_.diff_threshold) {
            IGT_LOG_DEBUG("Frame unchanged (diff=%.2f < %.2f), skipping OCR", diff, cfg_.diff_threshold);
            std::lock_guard<std::mutex> lock(mutex_);
            ++frames_skipped_;
            return;
        }
    }
    last_grid_ = grid;

    if (!dumped_screenshot_ && !cfg_.dump_screenshot_path.empty()) {
        dumped_screenshot_ = true;
        WriteFile(cfg_.dump_screenshot_path,
                  EncodeBMP24(frame.pixels.data(), frame.width, frame.height, frame.row_pitch, frame.format));
        IGT_LOG_INFO("Dumped captured frame to %s", cfg_.dump_screenshot_path.c_str());
    }

    RawBgrFrame bgr = EncodeRawBGR24(frame.pixels.data(), frame.width, frame.height, frame.row_pitch,
                                     frame.format, cfg_.max_capture_width);
    frame.pixels = {}; // release the full-size copy before the (slow) request
    if (bgr.bgr24.empty()) return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = ClientStatus::Busy;
    }

    const HttpHeaderList headers = {
        {"X-Image-Width", std::to_string(bgr.width)},
        {"X-Image-Height", std::to_string(bgr.height)},
        {"X-Image-Format", "bgr24"},
    };
    IGT_LOG_DEBUG("POST %zu bytes (%ux%u bgr24) -> %s:%u", bgr.bgr24.size(), bgr.width, bgr.height,
                  cfg_.server_host.c_str(), cfg_.server_port);
    const HttpResponse resp = HttpPost(cfg_.server_host, cfg_.server_port, "/", bgr.bgr24,
                                       "application/octet-stream", cfg_.request_timeout_ms, headers);

    std::vector<TranslationEntry> entries;
    std::string error = resp.ok ? std::string() : resp.error;
    if (resp.ok && !ParseTranslationJson(resp.body, entries, error)) {
        IGT_LOG_ERROR("Bad server JSON: %s (body: %.200s)", error.c_str(), resp.body.c_str());
    }
    if (!error.empty()) {
        IGT_LOG_ERROR("Translation request failed: %s", error.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = ClientStatus::Error;
        last_error_ = error;
        last_grid_.reset(); // retry the same frame once the server is back
        return;
    }

    // Map OCR boxes from the downscaled upload back to swapchain pixels.
    const float sx = static_cast<float>(frame.width) / static_cast<float>(bgr.width);
    const float sy = static_cast<float>(frame.height) / static_cast<float>(bgr.height);
    for (TranslationEntry& e : entries) {
        e.x = static_cast<int>(std::lround(static_cast<float>(e.x) * sx));
        e.y = static_cast<int>(std::lround(static_cast<float>(e.y) * sy));
        e.w *= sx;
        e.h *= sy;
    }

    auto header_float = [&](const char* key) {
        const auto it = resp.headers.find(key);
        return it == resp.headers.end() ? 0.0f : static_cast<float>(std::atof(it->second.c_str()));
    };
    std::lock_guard<std::mutex> lock(mutex_);
    last_ocr_ms_ = header_float("x-igt-ocr-ms");
    last_translate_ms_ = header_float("x-igt-translate-ms");
    last_total_ms_ = header_float("x-igt-total-ms");
    if (const auto it = resp.headers.find("x-igt-engine"); it != resp.headers.end()) engine_name_ = it->second;
    ApplyResponse(std::move(entries));
}

// Called with mutex_ held.
void TranslateClient::ApplyResponse(std::vector<TranslationEntry> entries) {
    const std::string timestamp = NowTimeString();
    bool appended = false;
    for (const TranslationEntry& e : entries) {
        if (!e.is_new) continue;
        std::string norm = NormalizeForDedup(e.message.empty() ? e.translation : e.message);
        if (norm.empty() || std::find(recent_norms_.begin(), recent_norms_.end(), norm) != recent_norms_.end()) {
            continue;
        }
        recent_norms_.push_back(std::move(norm));
        if (recent_norms_.size() > 64) recent_norms_.pop_front();

        feed_.push_back({next_seq_++, timestamp, e.message, e.translation.empty() ? e.message : e.translation});
        while (static_cast<int>(feed_.size()) > cfg_.feed_max_items) feed_.pop_front();
        appended = true;
    }
    if (appended) ++feed_revision_;

    entries_ = std::move(entries);
    last_error_.clear();
    status_ = (entries_.empty() && feed_.empty()) ? ClientStatus::Ready : ClientStatus::Done;
}

} // namespace igt
