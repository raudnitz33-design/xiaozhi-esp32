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
// Pomocné funkce
// ---------------------------------------------------------------------------

/** Parsuje port z URL tvaru "http://host:port/...". Vrací 0 při chybě. */
static int ParsePortFromUrl(const std::string& url) {
    // Najdi "://"
    auto pos = url.find("://");
    if (pos == std::string::npos) return 0;
    pos += 3;
    // Najdi ':'
    auto colon = url.find(':', pos);
    if (colon == std::string::npos) return 0;
    // Najdi '/' za dvojtečkou
    auto slash = url.find('/', colon);
    std::string port_str = (slash == std::string::npos)
                               ? url.substr(colon + 1)
                               : url.substr(colon + 1, slash - colon - 1);
    // výjimky jsou vypnuté – std::stoi by při nesmyslu robota shodil
    char* konec = nullptr;
    long port = strtol(port_str.c_str(), &konec, 10);
    return (konec && *konec == '\0' && port > 0 && port < 65536) ? (int)port : 0;
}

// ---------------------------------------------------------------------------
// ServerControlLink
// ---------------------------------------------------------------------------

ServerControlLink::ServerControlLink() = default;
ServerControlLink::~ServerControlLink() {
    // Úloha se nikdy neukončuje – to je záměr.
}

void ServerControlLink::Start() {
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true)) {
        return; // již spuštěno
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
// Sestavení URL
// ---------------------------------------------------------------------------

std::string ServerControlLink::BuildUrl() {
    std::string host = Settings("drzobot", false).GetString("server_ip");
    if (host.empty()) {
        return {};
    }

    int port = 8003; // výchozí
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
// Připojení a smyčka událostí jednoho socketu
// ---------------------------------------------------------------------------

bool ServerControlLink::ConnectAndRun(std::shared_ptr<WebSocket> ws) {
    std::string url = BuildUrl();
    if (url.empty()) {
        return false;
    }

    ws->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
    ws->SetHeader("Client-Id", Board::GetInstance().GetUuid().c_str());

    // Slabá reference pro callbacky (bezpečné vůči zničení socketu)
    std::weak_ptr<WebSocket> weak_ws = ws;

    // --- OnData: zpracování MCP zpráv ---
    ws->OnData([weak_ws](const char* data, size_t len, bool binary) {
        if (binary || data == nullptr || len == 0 || len > 4096) {
            return;
        }

        // Kopie do bufferu pro cJSON
        char* buf = static_cast<char*>(malloc(len + 1));
        if (!buf) return;
        memcpy(buf, data, len);
        buf[len] = '\0';

        cJSON* root = cJSON_Parse(buf);
        free(buf);
        if (!root) return;

        // Odesílač odpovědi – zachytí weak_ptr, mutex se řeší uvnitř Send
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

    // --- OnPing: odpovídáme z hlavní úlohy (stejný vzor jako websocket_protocol) ---
    ws->OnPing([weak_ws](const char* data, size_t len) {
        Application::GetInstance().Schedule(
            [weak_ws, payload = std::string(data, len)]() {
                if (auto ws = weak_ws.lock()) {
                    ws->SendPong(payload.data(), payload.size());
                }
            });
    });

    // --- Liveness: poslední pong čas ---
    auto last_pong = std::make_shared<std::atomic<TickType_t>>(xTaskGetTickCount());
    ws->OnPong([last_pong](const char*, size_t) {
        last_pong->store(xTaskGetTickCount(), std::memory_order_release);
    });

    // --- Připojení ---
    auto result = ws->Connect(url.c_str());
    if (!result) {
        ESP_LOGW(TAG, "Connect failed: %s", result.error().ToString().c_str());
        return false;
    }

    // Uložit sdílený socket
    {
        std::lock_guard<std::mutex> lock(mutex_);
        socket_ = ws;
    }
    connected_.store(true, std::memory_order_release);
    ESP_LOGI(TAG, "Connected to %s", url.c_str());

    // --- Aktivní smyčka: kontrola spojení každou sekundu, ping po 20 s, bez pongu 45 s = mrtvé ---
    TickType_t posledni_ping = xTaskGetTickCount();
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        TickType_t now = xTaskGetTickCount();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!socket_ || !socket_->IsConnected()) {
                ESP_LOGW(TAG, "Spojení se serverem spadlo");
                break;
            }
            if (now - posledni_ping >= pdMS_TO_TICKS(20000)) {
                socket_->Ping();
                posledni_ping = now;
            }
        }
        if (now - last_pong->load(std::memory_order_acquire) > pdMS_TO_TICKS(45000)) {
            ESP_LOGW(TAG, "Server neodpovídá na ping, zavírám");
            break;
        }
    }

    // Úklid
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (socket_) {
            socket_->Close();
            socket_.reset();
        }
    }
    connected_.store(false, std::memory_order_release);
    return true; // proběhlo (i když skončilo)
}

// ---------------------------------------------------------------------------
// Hlavní úloha – věčná smyčka s reconnectem
// ---------------------------------------------------------------------------

void ServerControlLink::TaskLoop() {
    int backoff_s = 2;

    while (true) {
        // Počkej, dokud nemáme IP serveru
        std::string host = Settings("drzobot", false).GetString("server_ip");
        if (host.empty()) {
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
            backoff_s = 2; // reset po úspěšném spojení (i když spadlo později)
        }

        ESP_LOGI(TAG, "Reconnecting in %d s", backoff_s);
        vTaskDelay(pdMS_TO_TICKS(backoff_s * 1000));
        if (backoff_s < 30) {
            backoff_s *= 2;
            if (backoff_s > 30) backoff_s = 30;
        }
    }
}
