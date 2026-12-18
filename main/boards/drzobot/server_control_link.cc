#include "server_control_link.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <cJSON.h>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "application.h"
#include "board.h"
#include "mcp_server.h"
#include "settings.h"
#include "system_info.h"
#include <web_socket.h>

static const char* TAG = "CtrlLink";

// ---------------------------------------------------------------------------
// Helper functions
// ---------------------------------------------------------------------------

/** Parses port from URL of the form "http://host:port/...". Returns 0 on error. */
static int ParsePortFromUrl(const std::string& url) {
    // Find "://"
    auto pos = url.find("://");
    if (pos == std::string::npos) return 0;
    pos += 3;
    // Find ':'
    auto colon = url.find(':', pos);
    if (colon == std::string::npos) return 0;
    // Find '/' after the colon
    auto slash = url.find('/', colon);
    std::string port_str = (slash == std::string::npos)
                               ? url.substr(colon + 1)
                               : url.substr(colon + 1, slash - colon - 1);
    // exceptions are disabled – std::stoi would crash the robot on garbage
    char* konec = nullptr;
    long port = strtol(port_str.c_str(), &konec, 10);
    return (konec && *konec == '\0' && port > 0 && port < 65536) ? (int)port : 0;
}

// ---------------------------------------------------------------------------
// ServerControlLink
// ---------------------------------------------------------------------------

ServerControlLink::ServerControlLink() = default;
ServerControlLink::~ServerControlLink() {
    // The task is never terminated – by design.
}

void ServerControlLink::Start() {
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true)) {
        return; // already started
    }

    auto task_func = [](void* arg) {
        static_cast<ServerControlLink*>(arg)->TaskLoop();
    };
    xTaskCreate(task_func, "ctrl_link", 6144, this, 3, nullptr);
}

bool ServerControlLink::IsConnected() const {
    return connected_.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------
// URL construction
// ---------------------------------------------------------------------------

std::string ServerControlLink::BuildUrl() {
    // Cloud (ADR-006): the OTA answer gives "wss://<domain>/xiaozhi/v1/". The control link
    // lives next to it on the same domain, so swap only the path. TLS is chosen by
    // WebSocket::Connect from the "wss" scheme. Plain ws:// keeps the proven LAN way below
    // (server_ip from mDNS), which also survives a stale address in the OTA answer.
    std::string ws_url = Settings("websocket", false).GetString("url");
    const std::string rozhovor = "/xiaozhi/v1";
    if (ws_url.rfind("wss://", 0) == 0) {
        auto cesta = ws_url.find(rozhovor);
        if (cesta != std::string::npos) {
            return ws_url.substr(0, cesta) + "/xiaozhi/ovladani/";
        }
    }

    std::string host = Settings("drzobot", false).GetString("server_ip");
    if (host.empty()) {
        return {};
    }

    int port = 8003; // default
    std::string ota = Settings("wifi", false).GetString("ota_url");
    if (ota.empty()) {
        ota = CONFIG_OTA_URL;
    }
    int parsed = ParsePortFromUrl(ota);
    if (parsed > 0) {
        port = parsed;
    }

    // ws://<host>:<port>/xiaozhi/ovladani/
    std::string url = "ws://" + host + ":" + std::to_string(port) + "/xiaozhi/ovladani/";
    return url;
}

// ---------------------------------------------------------------------------
// Connection and event loop of a single socket
// ---------------------------------------------------------------------------

bool ServerControlLink::ConnectAndRun(std::shared_ptr<WebSocket> ws) {
    std::string url = BuildUrl();
    if (url.empty()) {
        return false;
    }

    ws->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
    ws->SetHeader("Client-Id", Board::GetInstance().GetUuid().c_str());
    // Same token as the conversation channel (websocket_protocol.cc). With pairing on,
    // the server accepts the control link only with this robot's token.
    std::string token = Settings("websocket", false).GetString("token");
    if (!token.empty()) {
        if (token.find(' ') == std::string::npos) {
            token = "Bearer " + token;
        }
        ws->SetHeader("Authorization", token.c_str());
    }

    // Weak reference for callbacks (safe against socket destruction)
    std::weak_ptr<WebSocket> weak_ws = ws;

    // --- OnData: MCP message processing ---
    ws->OnData([weak_ws](const char* data, size_t len, bool binary) {
        if (binary || data == nullptr || len == 0 || len > 4096) {
            return;
        }

        // Copy to buffer for cJSON
        char* buf = static_cast<char*>(malloc(len + 1));
        if (!buf) return;
        memcpy(buf, data, len);
        buf[len] = '\0';

        cJSON* root = cJSON_Parse(buf);
        free(buf);
        if (!root) return;

        // Response sender – captures weak_ptr, mutex is handled inside Send
        auto sender = [weak_ws](const std::string& payload) {
            if (auto ws = weak_ws.lock()) {
                ws->Send(payload);
            }
        };

        cJSON* payload = nullptr;
        cJSON* type = cJSON_GetObjectItem(root, "type");
        if (type && cJSON_IsString(type) && strcmp(type->valuestring, "mcp") == 0) {
            payload = cJSON_GetObjectItem(root, "payload");
            if (payload) {
                cJSON_DetachItemViaPointer(root, payload);
                McpServer::GetInstance().ParseMessage(payload, sender);
                cJSON_Delete(payload);
            }
        } else {
            payload = cJSON_Duplicate(root, 1);
            if (payload) {
                McpServer::GetInstance().ParseMessage(payload, sender);
                cJSON_Delete(payload);
            }
        }
        cJSON_Delete(root);
    });

    // --- OnPing: respond from the main task (same pattern as websocket_protocol) ---
    ws->OnPing([weak_ws](const char* data, size_t len) {
        Application::GetInstance().Schedule(
            [weak_ws, payload = std::string(data, len)]() {
                if (auto ws = weak_ws.lock()) {
                    ws->SendPong(payload.data(), payload.size());
                }
            });
    });

    // --- Liveness: last pong time ---
    auto last_pong = std::make_shared<std::atomic<TickType_t>>(xTaskGetTickCount());
    ws->OnPong([last_pong](const char*, size_t) {
        last_pong->store(xTaskGetTickCount(), std::memory_order_release);
    });

    // --- Connection ---
    auto result = ws->Connect(url.c_str());
    if (!result) {
        ESP_LOGW(TAG, "Connect failed: %s", result.error().ToString().c_str());
        return false;
    }

    // Store shared socket
    {
        std::lock_guard<std::mutex> lock(mutex_);
        socket_ = ws;
    }
    connected_.store(true, std::memory_order_release);
    ESP_LOGI(TAG, "Connected to %s%s", url.c_str(), token.empty() ? "" : " (with token)");

    // --- Active loop: check connection every second, ping after 20 s, no pong for 45 s = dead ---
    TickType_t posledni_ping = xTaskGetTickCount();
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        TickType_t now = xTaskGetTickCount();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!socket_ || !socket_->IsConnected()) {
                ESP_LOGW(TAG, "Server connection dropped");
                break;
            }
            if (now - posledni_ping >= pdMS_TO_TICKS(20000)) {
                socket_->Ping();
                posledni_ping = now;
            }
        }
        if (now - last_pong->load(std::memory_order_acquire) > pdMS_TO_TICKS(45000)) {
            ESP_LOGW(TAG, "Server not responding to ping, closing");
            break;
        }
    }

    // Cleanup
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (socket_) {
            socket_->Close();
            socket_.reset();
        }
    }
    connected_.store(false, std::memory_order_release);
    return true; // completed (even if it ended)
}

// ---------------------------------------------------------------------------
// Main task – infinite loop with reconnect
// ---------------------------------------------------------------------------

void ServerControlLink::TaskLoop() {
    int backoff_s = 2;

    while (true) {
        // Wait until we know where the server is (cloud wss:// URL or LAN server IP)
        if (BuildUrl().empty()) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        auto ws = Board::GetInstance().GetNetwork()->CreateWebSocket(2);
        if (!ws) {
            ESP_LOGE(TAG, "CreateWebSocket failed");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        bool ok = ConnectAndRun(std::shared_ptr<WebSocket>(std::move(ws)));
        if (ok) {
            backoff_s = 2; // reset after successful connection (even if it dropped later)
        }

        ESP_LOGI(TAG, "Reconnecting in %d s", backoff_s);
        vTaskDelay(pdMS_TO_TICKS(backoff_s * 1000));
        if (backoff_s < 30) {
            backoff_s *= 2;
            if (backoff_s > 30) backoff_s = 30;
        }
    }
}
