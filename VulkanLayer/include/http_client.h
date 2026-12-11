#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace igt {

struct HttpResponse {
    bool ok = false;
    int status_code = 0;
    std::string body;
    std::string error;
};

// Performs an HTTP/1.1 POST request with raw binary payload.
// Zero external shared library dependencies: POSIX sockets on Linux, WinHTTP on Windows.
HttpResponse HttpPostBinary(
    const std::string& host,
    uint16_t port,
    const std::string& path,
    const std::vector<uint8_t>& payload,
    const std::string& content_type,
    int timeout_ms);

} // namespace igt
