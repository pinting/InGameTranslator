#include "config.h"
#include "font_atlas.h"
#include "http_client.h"
#include "image_encoder.h"
#include "input.h"
#include "translate_client.h"

#include <arpa/inet.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace igt;

namespace {

void TestBmpEncoder() {
    // 3x2 image (odd width to test 4-byte row padding: 3*3=9 -> padded stride 12)
    uint8_t bgra[3 * 2 * 4] = {
        // Row 0 (top): Red (0,0,255), Green (0,255,0), Blue (255,0,0)
        0, 0, 255, 255,   0, 255, 0, 255,   255, 0, 0, 255,
        // Row 1 (bottom): White, Black, Yellow (0,255,255)
        255, 255, 255, 255,  0, 0, 0, 255,  0, 255, 255, 255,
    };

    auto bmp = EncodeBMP24(bgra, 3, 2, 3 * 4, PixelFormat::BGRA8);
    assert(bmp.size() == 54 + 12 * 2);
    assert(bmp[0] == 'B' && bmp[1] == 'M');

    // Bottom-up BMP: first pixel row in file is row 1 (bottom): White, Black, Yellow
    const uint8_t* p = bmp.data() + 54;
    assert(p[0] == 255 && p[1] == 255 && p[2] == 255); // White
    assert(p[3] == 0   && p[4] == 0   && p[5] == 0);   // Black
    assert(p[6] == 0   && p[7] == 255 && p[8] == 255); // Yellow (BGR)

    // Second pixel row in file is row 0 (top): Red, Green, Blue
    const uint8_t* p2 = bmp.data() + 54 + 12;
    assert(p2[0] == 0   && p2[1] == 0   && p2[2] == 255); // Red (BGR)
    assert(p2[3] == 0   && p2[4] == 255 && p2[5] == 0);   // Green (BGR)
    assert(p2[6] == 255 && p2[7] == 0   && p2[8] == 0);   // Blue (BGR)

    // RGBA8 test
    uint8_t rgba[4] = {10, 20, 30, 255};
    auto bmp_rgba = EncodeBMP24(rgba, 1, 1, 4, PixelFormat::RGBA8);
    assert(bmp_rgba.size() == 54 + 4);
    assert(bmp_rgba[54] == 30 && bmp_rgba[55] == 20 && bmp_rgba[56] == 10);

    // 10-bit A2B10G10R10 test (R=1023, G=512, B=0)
    uint32_t pix10 = (1023u << 0) | (512u << 10) | (0u << 20) | (3u << 30);
    auto bmp10 = EncodeBMP24(reinterpret_cast<const uint8_t*>(&pix10), 1, 1, 4, PixelFormat::A2B10G10R10);
    assert(bmp10.size() == 54 + 4);
    assert(bmp10[54] == 0 && bmp10[55] >= 127 && bmp10[55] <= 128 && bmp10[56] == 255);

    // RGBA16F test (R=1.0 -> 0x3C00, G=0.0 -> 0x0000, B=0.5 -> 0x3800)
    uint16_t pix16f[4] = {0x3C00, 0x0000, 0x3800, 0x3C00};
    auto bmp16 = EncodeBMP24(reinterpret_cast<const uint8_t*>(pix16f), 1, 1, 8, PixelFormat::RGBA16F);
    assert(bmp16.size() == 54 + 4);
    assert(bmp16[56] == 255); // R=1.0 -> 255
    assert(bmp16[55] == 0);   // G=0.0 -> 0
    assert(bmp16[54] > 180 && bmp16[54] < 195); // B=0.5 linear -> ~188 sRGB

    // Zero-copy raw BGR24 & frame diff grid test
    auto raw = EncodeRawBGR24(bgra, 3, 2, 3 * 4, PixelFormat::BGRA8);
    assert(raw.width == 3 && raw.height == 2 && raw.bgr24.size() == 3 * 2 * 3);
    assert(raw.bgr24[0] == 0 && raw.bgr24[1] == 0 && raw.bgr24[2] == 255); // Row 0 col 0 Red (BGR)

    auto g1 = ComputeFrameDiffGrid(bgra, 3, 2, 3 * 4, PixelFormat::BGRA8);
    auto g2 = ComputeFrameDiffGrid(bgra, 3, 2, 3 * 4, PixelFormat::BGRA8);
    assert(ComputeFrameGridDiff(g1, g2) == 0.0f);
    uint8_t white_img[3 * 2 * 4];
    std::memset(white_img, 255, sizeof(white_img));
    auto g3 = ComputeFrameDiffGrid(white_img, 3, 2, 3 * 4, PixelFormat::BGRA8);
    assert(ComputeFrameGridDiff(g1, g3) > 50.0f);

    std::printf("[PASS] TestBmpEncoder\n");
}

void TestUtf8AndFontAtlas() {
    std::string s = "A\xC3\xB1\xE2\x82\xAC\xF0\x9F\x98\x80"; // A, ñ (U+00F1), € (U+20AC), 😀 (U+1F600)
    const char* p = s.data();
    const char* end = p + s.size();
    assert(NextUtf8Codepoint(p, end) == 'A');
    assert(NextUtf8Codepoint(p, end) == 0x00F1u);
    assert(NextUtf8Codepoint(p, end) == 0x20ACu);
    assert(NextUtf8Codepoint(p, end) == 0x1F600u);
    assert(p == end);

    FontAtlas atlas;
    assert(atlas.Init("", 32.0f));
    assert(atlas.Version() >= 1);
    assert(atlas.Pixels()[0] == 255); // solid white block at (0,0)
    auto tm = atlas.MeasureText("Hello World", 28.0f);
    assert(tm.width > 50.0f && tm.height > 10.0f);

    std::printf("[PASS] TestUtf8AndFontAtlas (ttf=%d)\n", atlas.UsingTtf() ? 1 : 0);
}

void TestConfigParser() {
    Config cfg;
    ParseConfigText(R"(
        # comment line
        host = 192.168.1.10
        port = 9999
        translate_key = F9
        toggle_key = F10
        backdrop = false
        stretch = true
        shadow_radius = 3.5
        debug = yes
    )", cfg);

    assert(cfg.server_host == "192.168.1.10");
    assert(cfg.server_port == 9999);
    assert(cfg.translate_key == "F9");
    assert(cfg.toggle_key == "F10");
    assert(cfg.draw_backdrop == false);
    assert(cfg.stretch_to_box == true);
    assert(cfg.shadow_radius > 3.4f && cfg.shadow_radius < 3.6f);
    assert(cfg.debug_log == true);

    std::printf("[PASS] TestConfigParser\n");
}

void TestJsonParser() {
    std::vector<TranslationEntry> entries;
    std::string err;

    // Empty array
    assert(ParseTranslationJson("[]", entries, err));
    assert(entries.empty());

    // Escaped Unicode + extra fields + floats
    const std::string sample = R"([
        {
            "x": 100,
            "y": 200,
            "w": 320.5,
            "h": 48,
            "message": "\u00bfC\u00f3mo est\u00e1s?",
            "translation": "How are you? \"Friend\" \uD83D\uDE00",
            "extra_nested": {"a": [1, true, null, false]}
        },
        {
            "x": 10,
            "y": 20,
            "w": 80,
            "h": 24,
            "message": "Hola",
            "translation": "Hello"
        }
    ])";

    assert(ParseTranslationJson(sample, entries, err));
    assert(entries.size() == 2);
    assert(entries[0].x == 100 && entries[0].y == 200);
    assert(entries[0].w > 320.0f && entries[0].h == 48.0f);
    assert(entries[0].message == "\xC2\xBF" "C\xC3\xB3mo est\xC3\xA1s?");
    assert(entries[0].translation == "How are you? \"Friend\" \xF0\x9F\x98\x80");
    assert(entries[1].message == "Hola");
    assert(entries[1].translation == "Hello");

    // Malformed JSON
    assert(!ParseTranslationJson("{not an array}", entries, err));
    assert(!err.empty());

    std::printf("[PASS] TestJsonParser\n");
}

void TestHttpAndTranslateClient() {
    // Start a tiny local HTTP server on an ephemeral port
    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(srv >= 0);
    int opt = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    assert(::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);
    assert(::listen(srv, 4) == 0);

    std::string received_payload;
    std::thread server_thread([srv, &received_payload]() {
        int cli = ::accept(srv, nullptr, nullptr);
        if (cli < 0) return;

        std::string req;
        char buf[4096];
        size_t header_end = std::string::npos;
        size_t content_len = 0;
        while (true) {
            ssize_t n = ::recv(cli, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, static_cast<size_t>(n));
            if (header_end == std::string::npos) {
                header_end = req.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    size_t cl = req.find("Content-Length:");
                    if (cl != std::string::npos) {
                        content_len = std::stoul(req.substr(cl + 15));
                    }
                }
            }
            if (header_end != std::string::npos && req.size() >= header_end + 4 + content_len) {
                break;
            }
        }
        if (header_end != std::string::npos) {
            received_payload = req.substr(header_end + 4, content_len);
        }

        const std::string body = R"([{"x":50,"y":60,"w":200,"h":40,"message":"Hola mundo","translation":"Hello world"}])";
        std::string resp =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: " + std::to_string(body.size()) + "\r\n"
            "Connection: close\r\n\r\n" + body;
        ::send(cli, resp.data(), resp.size(), 0);
        ::close(cli);
        ::close(srv);
    });

    Config cfg;
    cfg.server_host = "127.0.0.1";
    cfg.server_port = port;
    cfg.request_timeout_ms = 5000;

    TranslateClient client(cfg);
    client.Start();

    uint8_t px[4] = {10, 20, 30, 255};
    auto bmp = EncodeBMP24(px, 1, 1, 4, PixelFormat::BGRA8);
    client.SubmitScreenshot(bmp);

    ClientSnapshot snap;
    for (int i = 0; i < 100; ++i) {
        snap = client.GetSnapshot();
        if (snap.status == ClientStatus::Done || snap.status == ClientStatus::Error) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    server_thread.join();

    assert(snap.status == ClientStatus::Done);
    assert(snap.entries.size() == 1);
    assert(snap.entries[0].message == "Hola mundo");
    assert(snap.entries[0].translation == "Hello world");
    assert(received_payload.size() == bmp.size());
    assert(received_payload[0] == 'B' && received_payload[1] == 'M');

    client.ClearEntries();
    snap = client.GetSnapshot();
    assert(snap.status == ClientStatus::Ready);
    assert(snap.entries.empty());
    client.Stop();

    std::printf("[PASS] TestHttpAndTranslateClient\n");
}

void TestControlSocketInput() {
    std::string sock_path = "/tmp/igt_unit_test_" + std::to_string(::getpid()) + ".sock";
    Config cfg;
    cfg.control_socket = sock_path;

    InputController input;
    input.Init(cfg);

    auto send_cmd = [&](const char* cmd) {
        int fd = ::socket(AF_UNIX, SOCK_DGRAM, 0);
        assert(fd >= 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
        ssize_t n = ::sendto(fd, cmd, std::strlen(cmd), 0,
                             reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        assert(n > 0);
        ::close(fd);
    };

    send_cmd("scan");
    auto a1 = input.Poll();
    assert(a1.trigger_translate && !a1.trigger_toggle && !a1.trigger_clear);

    send_cmd("toggle");
    auto a2 = input.Poll();
    assert(!a2.trigger_translate && a2.trigger_toggle && !a2.trigger_clear);

    send_cmd("clear");
    auto a3 = input.Poll();
    assert(!a3.trigger_translate && !a3.trigger_toggle && a3.trigger_clear);

    input.Shutdown();
    std::printf("[PASS] TestControlSocketInput\n");
}

} // namespace

int main() {
    TestBmpEncoder();
    TestUtf8AndFontAtlas();
    TestConfigParser();
    TestJsonParser();
    TestHttpAndTranslateClient();
    TestControlSocketInput();
    std::printf("ALL UNIT TESTS PASSED\n");
    return 0;
}
