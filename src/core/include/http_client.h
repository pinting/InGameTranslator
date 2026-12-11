#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace igt {

struct HttpResponse {
    bool ok = false;
    int status_code = 0;
    std::string body;
    std::unordered_map<std::string, std::string> headers; // lower-cased header keys
    std::string error;
};

using HttpHeaderList = std::vector<std::pair<std::string, std::string>>;

// Performs an HTTP/1.1 POST request with raw binary payload and optional custom headers.
// Zero external shared library dependencies: POSIX sockets on Linux, WinHTTP on Windows.
HttpResponse HttpPostBinary(
    const std::string& host,
    uint16_t port,
    const std::string& path,
    const std::vector<uint8_t>& payload,
    const std::string& content_type,
    int timeout_ms,
    const HttpHeaderList& extra_headers = {});

} // namespace igt
