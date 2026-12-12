#pragma once

#include "config.h"
#include "image_encoder.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace igt {

// One OCR line returned by the server, in swapchain pixel coordinates.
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

enum class ClientStatus { Ready, Busy, Done, Error };

struct ClientSnapshot {
    ClientStatus status = ClientStatus::Ready;
    std::vector<TranslationEntry> entries;
    std::vector<FeedItem> feed;
    uint64_t feed_revision = 0;
    uint64_t frames_skipped = 0;
    std::string last_error;
    float last_ocr_ms = 0.0f;
    float last_translate_ms = 0.0f;
    float last_total_ms = 0.0f;
    std::string engine_name;
};

// A CPU copy of a presented back buffer, handed over by a graphics backend.
struct CapturedFrame {
    std::vector<uint8_t> pixels;
    uint32_t width = 0;
    uint32_t height = 0;
    size_t row_pitch = 0;
    PixelFormat format = PixelFormat::BGRA8;
    bool forced = false; // bypass the frame-diff check
};

// Parses the JSON array returned by the server into TranslationEntry items.
bool ParseTranslationJson(const std::string& json_text, std::vector<TranslationEntry>& out, std::string& error);

// Background worker: frame diff -> downscale -> HTTP POST -> feed/overlay state.
class TranslateClient {
public:
    explicit TranslateClient(const Config& cfg);
    ~TranslateClient();

    TranslateClient(const TranslateClient&) = delete;
    TranslateClient& operator=(const TranslateClient&) = delete;

    // Replaces any frame still waiting to be processed.
    void SubmitFrame(CapturedFrame frame);

    // True while a frame is queued or a request is in flight.
    bool IsBusy() const;

    // Clears entries, feed and diff history and asks the server to /reset its dedup state.
    void Clear();

    ClientSnapshot GetSnapshot() const;

private:
    void WorkerLoop();
    void Process(CapturedFrame& frame);
    void ApplyResponse(std::vector<TranslationEntry> entries);

    const Config cfg_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool running_ = true;
    bool reset_requested_ = false;
    bool in_flight_ = false;
    std::optional<CapturedFrame> pending_;

    // Worker-thread only
    std::optional<FrameDiffGrid> last_grid_;
    bool dumped_screenshot_ = false;

    // Shared state (guarded by mutex_)
    ClientStatus status_ = ClientStatus::Ready;
    std::vector<TranslationEntry> entries_;
    std::deque<FeedItem> feed_;
    std::deque<std::string> recent_norms_;
    uint64_t next_seq_ = 1;
    uint64_t feed_revision_ = 0;
    uint64_t frames_skipped_ = 0;
    bool clear_diff_ = false;
    std::string last_error_;
    float last_ocr_ms_ = 0.0f;
    float last_translate_ms_ = 0.0f;
    float last_total_ms_ = 0.0f;
    std::string engine_name_;
};

} // namespace igt
