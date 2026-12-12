#ifndef SERVER_CONTROL_LINK_H
#define SERVER_CONTROL_LINK_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

class WebSocket;

/**
 * @brief Trvalé odchozí WebSocket spojení na server pro příjem MCP příkazů.
 *
 * Udržuje jedno spojení, přes které server posílá JSON-RPC příkazy
 * a robot odpovídá.  Automaticky reconnectuje s exponenciálním backoffem.
 */
class ServerControlLink {
public:
    ServerControlLink();
    ~ServerControlLink();

    /** Spustí interní FreeRTOS úlohu (idempotentní). */
    void Start();

    /** Vrací true, pokud je websocket právě připojen. */
    bool IsConnected() const;

private:
    void TaskLoop();

    std::string BuildUrl();
    bool ConnectAndRun(std::shared_ptr<WebSocket> ws);

    // Sdílený socket – chráněno mutexem.
    mutable std::mutex mutex_;
    std::shared_ptr<WebSocket> socket_;

    std::atomic<bool> started_{false};
    std::atomic<bool> connected_{false};
};

#endif // SERVER_CONTROL_LINK_H
