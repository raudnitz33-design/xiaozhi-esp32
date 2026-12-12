#ifndef SERVER_CONTROL_LINK_H
#define SERVER_CONTROL_LINK_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

class WebSocket;

/**
 * @brief Persistent outgoing WebSocket connection to the server for receiving MCP commands.
 *
 * Maintains a single connection over which the server sends JSON-RPC commands
 * and the robot responds. Automatically reconnects with exponential backoff.
 */
class ServerControlLink {
public:
    ServerControlLink();
    ~ServerControlLink();

    /** Starts the internal FreeRTOS task (idempotent). */
    void Start();

    /** Returns true if the websocket is currently connected. */
    bool IsConnected() const;

private:
    void TaskLoop();

    std::string BuildUrl();
    bool ConnectAndRun(std::shared_ptr<WebSocket> ws);

    // Shared socket – protected by mutex.
    mutable std::mutex mutex_;
    std::shared_ptr<WebSocket> socket_;

    std::atomic<bool> started_{false};
    std::atomic<bool> connected_{false};
};

#endif // SERVER_CONTROL_LINK_H
