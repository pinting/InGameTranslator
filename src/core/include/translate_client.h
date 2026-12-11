#pragma once

#include "config.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace igt {

struct TranslationEntry {
    int x = 0;
    int y = 0;
    float w = 0.0f;
    float h = 0.0f;
    std::string message;
    std::string translation;
    bool is_new = true;
    int id = 0;
};

struct FeedItem {
    uint64_t seq = 0;
    std::string timestamp;
    std::string message;
    std::string translation;
};

enum class ClientStatus {
    Ready,
    InProgress,
    Done,
    Error,
};

struct ClientSnapshot {
    ClientStatus status = ClientStatus::Ready;
    std::vector<TranslationEntry> entries;
    std::vector<FeedItem> feed;
    uint64_t feed_revision = 0;
    std::string last_error;
    float last_ocr_ms = 0.0f;
    float last_translate_ms = 0.0f;
    float last_total_ms = 0.0f;
    std::string engine_name;
};

// Parses the JSON array returned by src/server/server.py into TranslationEntry items.
bool ParseTranslationJson(
    const std::string& json_text,
    std::vector<TranslationEntry>& out_entries,
    std::string& out_error);

class TranslateClient {
public:
    explicit TranslateClient(const Config& cfg);
    ~TranslateClient();

    TranslateClient(const TranslateClient&) = delete;
    TranslateClient& operator=(const TranslateClient&) = delete;

    void Start();
    void Stop();

    // Enqueues an encoded BMP screenshot for async HTTP POST to the Python backend.
    void SubmitScreenshot(std::vector<uint8_t> bmp_bytes);

    // Enqueues zero-copy raw BGR24 bytes for ultra-fast decoding in src/server/server.py.
    // coord_scale_x/y map OCR boxes back to swapchain resolution when frames are downscaled.
    void SubmitRawFrame(
        std::vector<uint8_t> bgr24_bytes,
        uint32_t width,
        uint32_t height,
        float coord_scale_x = 1.0f,
        float coord_scale_y = 1.0f);

    // Returns true if a request is currently in flight or queued.
    bool IsBusy() const;

    // Clears displayed entries & scrolling feed history and notifies server /reset.
    void ClearEntries();

    ClientSnapshot GetSnapshot() const;

private:
    struct PendingRequest {
        std::vector<uint8_t> payload;
        bool is_raw_bgr = false;
        uint32_t raw_width = 0;
        uint32_t raw_height = 0;
        float coord_scale_x = 1.0f;
        float coord_scale_y = 1.0f;
    };

    void WorkerLoop();
    static std::string NowTimeString();
    static std::string NormalizeForDedup(const std::string& s);

    Config cfg_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool running_ = false;
    bool has_pending_request_ = false;
    bool pending_reset_ = false;
    bool in_flight_ = false;
    PendingRequest pending_;

    ClientStatus status_ = ClientStatus::Ready;
    std::vector<TranslationEntry> entries_;
    std::deque<FeedItem> feed_;
    std::deque<std::string> recent_norms_;
    uint64_t next_seq_ = 1;
    uint64_t feed_revision_ = 0;
    std::string last_error_;
    float last_ocr_ms_ = 0.0f;
    float last_translate_ms_ = 0.0f;
    float last_total_ms_ = 0.0f;
    std::string engine_name_;
};

} // namespace igt
