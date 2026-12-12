#include "http_client.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace igt {

namespace {

std::string ToLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string TrimCopy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

void ParseResponseHeaders(const std::string& raw_headers, std::unordered_map<std::string, std::string>& out) {
    std::istringstream iss(raw_headers);
    std::string line;
    bool first = true;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) { first = false; continue; }
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = ToLowerCopy(TrimCopy(line.substr(0, colon)));
        std::string val = TrimCopy(line.substr(colon + 1));
        if (!key.empty()) out[key] = val;
    }
}

} // namespace

#ifdef _WIN32

namespace {
std::wstring ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &out[0], len);
    return out;
}

std::string ToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), &out[0], len, nullptr, nullptr);
    return out;
}
} // namespace

HttpResponse HttpPost(
    const std::string& host,
    uint16_t port,
    const std::string& path,
    const std::vector<uint8_t>& payload,
    const std::string& content_type,
    int timeout_ms,
    const HttpHeaderList& extra_headers) {
    HttpResponse resp;
    HINTERNET session = WinHttpOpen(
        L"InGameTranslator/3.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session) {
        resp.error = "WinHttpOpen failed";
        return resp;
    }

    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    std::wstring whost = ToWide(host);
    std::wstring wpath = ToWide(path.empty() ? "/" : path);
    HINTERNET connect = WinHttpConnect(session, whost.c_str(), port, 0);
    if (!connect) {
        resp.error = "WinHttpConnect failed";
        WinHttpCloseHandle(session);
        return resp;
    }

    HINTERNET request = WinHttpOpenRequest(
        connect, L"POST", wpath.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!request) {
        resp.error = "WinHttpOpenRequest failed";
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return resp;
    }

    std::ostringstream hdrs;
    hdrs << "Content-Type: " << content_type << "\r\n";
    for (const auto& kv : extra_headers) {
        hdrs << kv.first << ": " << kv.second << "\r\n";
    }
    std::wstring headers = ToWide(hdrs.str());

    BOOL sent = WinHttpSendRequest(
        request,
        headers.c_str(),
        static_cast<DWORD>(headers.size()),
        payload.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<uint8_t*>(payload.data()),
        static_cast<DWORD>(payload.size()),
        static_cast<DWORD>(payload.size()),
        0);

    if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
        resp.error = "WinHttpSendRequest/ReceiveResponse failed";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return resp;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) {
        resp.status_code = static_cast<int>(status);
    }

    DWORD raw_hdr_bytes = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &raw_hdr_bytes, WINHTTP_NO_HEADER_INDEX);
    if (raw_hdr_bytes > 0) {
        std::wstring wh(raw_hdr_bytes / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                &wh[0], &raw_hdr_bytes, WINHTTP_NO_HEADER_INDEX)) {
            ParseResponseHeaders(ToUtf8(wh), resp.headers);
        }
    }

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(request, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request, &chunk[0], avail, &read_bytes)) break;
        resp.body.append(chunk.data(), read_bytes);
    }

    resp.ok = (resp.status_code >= 200 && resp.status_code < 300);
    if (!resp.ok && resp.error.empty()) {
        resp.error = "HTTP status " + std::to_string(resp.status_code);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return resp;
}

#else

namespace {

bool SendAll(int fd, const uint8_t* data, size_t len, int timeout_ms) {
    size_t sent_total = 0;
    while (sent_total < len) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr <= 0) return false;
#ifdef MSG_NOSIGNAL
        ssize_t n = ::send(fd, data + sent_total, len - sent_total, MSG_NOSIGNAL);
#else
        ssize_t n = ::send(fd, data + sent_total, len - sent_total, 0);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent_total += static_cast<size_t>(n);
    }
    return true;
}

std::string DecodeChunkedBody(const std::string& raw) {
    std::string out;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t line_end = raw.find("\r\n", pos);
        if (line_end == std::string::npos) break;
        std::string size_str = raw.substr(pos, line_end - pos);
        size_t semi = size_str.find(';');
        if (semi != std::string::npos) size_str = size_str.substr(0, semi);
        size_t chunk_len = 0;
        try {
            chunk_len = std::stoul(size_str, nullptr, 16);
        } catch (...) {
            break;
        }
        pos = line_end + 2;
        if (chunk_len == 0) break;
        if (pos + chunk_len > raw.size()) {
            out.append(raw.data() + pos, raw.size() - pos);
            break;
        }
        out.append(raw.data() + pos, chunk_len);
        pos += chunk_len + 2;
    }
    return out;
}

} // namespace

HttpResponse HttpPost(
    const std::string& host,
    uint16_t port,
    const std::string& path,
    const std::vector<uint8_t>& payload,
    const std::string& content_type,
    int timeout_ms,
    const HttpHeaderList& extra_headers) {
    HttpResponse resp;

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string port_str = std::to_string(port);
    struct addrinfo* res = nullptr;
    int gai = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        resp.error = std::string("getaddrinfo failed: ") + ::gai_strerror(gai);
        return resp;
    }

    int fd = -1;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int cr = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (cr < 0 && errno == EINPROGRESS) {
            struct pollfd pfd {};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            int pr = ::poll(&pfd, 1, std::min(timeout_ms, 5000));
            if (pr > 0) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                    cr = 0;
                }
            }
        }

        if (cr == 0) {
            if (flags >= 0) ::fcntl(fd, F_SETFL, flags);
            break;
        }
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);

    if (fd < 0) {
        resp.error = "Failed to connect to " + host + ":" + port_str;
        return resp;
    }

    struct timeval tv {};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::string req_path = path.empty() ? "/" : path;
    std::ostringstream req;
    req << "POST " << req_path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "User-Agent: InGameTranslator/3.0\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << payload.size() << "\r\n";
    for (const auto& kv : extra_headers) {
        req << kv.first << ": " << kv.second << "\r\n";
    }
    req << "Connection: close\r\n\r\n";

    std::string header_str = req.str();
    if (!SendAll(fd, reinterpret_cast<const uint8_t*>(header_str.data()), header_str.size(), timeout_ms) ||
        (!payload.empty() && !SendAll(fd, payload.data(), payload.size(), timeout_ms))) {
        resp.error = "Failed to send HTTP request";
        ::close(fd);
        return resp;
    }

    std::string raw_response;
    char buf[8192];
    for (;;) {
        struct pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr == 0) {
            resp.error = "Timed out waiting for HTTP response";
            ::close(fd);
            return resp;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            resp.error = "poll() failed while reading HTTP response";
            ::close(fd);
            return resp;
        }
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            resp.error = "recv() failed while reading HTTP response";
            ::close(fd);
            return resp;
        }
        if (n == 0) break;
        raw_response.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);

    size_t header_end = raw_response.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        resp.error = "Malformed HTTP response (no header terminator)";
        return resp;
    }

    std::string headers_part = raw_response.substr(0, header_end);
    std::string body_part = raw_response.substr(header_end + 4);

    size_t first_sp = headers_part.find(' ');
    if (first_sp != std::string::npos) {
        try {
            resp.status_code = std::stoi(headers_part.substr(first_sp + 1));
        } catch (...) {
            resp.status_code = 0;
        }
    }

    ParseResponseHeaders(headers_part, resp.headers);
    auto te_it = resp.headers.find("transfer-encoding");
    if (te_it != resp.headers.end() && ToLowerCopy(te_it->second).find("chunked") != std::string::npos) {
        resp.body = DecodeChunkedBody(body_part);
    } else {
        resp.body = std::move(body_part);
    }

    resp.ok = (resp.status_code >= 200 && resp.status_code < 300);
    if (!resp.ok) {
        resp.error = "HTTP status " + std::to_string(resp.status_code);
    }
    return resp;
}

#endif

} // namespace igt
