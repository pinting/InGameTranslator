#pragma once

#include "config.h"

#include <condition_variable>
#include <cstdint>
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
    std::string last_error;
};

// Parses the JSON array returned by Server/server.py into TranslationEntry items.
// Returns true on valid JSON array (even if empty), false on parse error.
bool ParseTranslationJson(const std::string& json_text, std::vector<TranslationEntry>& out_entries, std::string& out_error);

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

    // Clears displayed entries and resets status to Ready.
    void ClearEntries();

    ClientSnapshot GetSnapshot() const;

private:
    void WorkerLoop();

    Config cfg_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool running_ = false;
    bool has_pending_request_ = false;
    std::vector<uint8_t> pending_payload_;

    ClientStatus status_ = ClientStatus::Ready;
    std::vector<TranslationEntry> entries_;
    std::string last_error_;
};

} // namespace igt
