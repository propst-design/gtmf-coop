#pragma once
#include "../common/protocol.h"
#include <vector>
#include <functional>
#include <mutex>
#include <thread>
#include <atomic>
#include <deque>
#include <string>

namespace gtmf::ipc {

struct RawMessage {
    proto::MsgType type;
    std::vector<uint8_t> payload;
};

class IpcClient {
public:
    using MessageHandler = std::function<void(proto::MsgType, const uint8_t*, size_t)>;

    void start(int slot, bool is_tacgame, MessageHandler handler);
    void stop();

    bool is_connected() const { return m_connected.load(); }
    void send(proto::MsgType type, const void* data, size_t len);
    void flush_outbox(uint32_t timeout_ms);

private:
    void io_loop();
    bool try_connect();
    bool write_all(void* pipe_handle, const void* buf, size_t len);
    bool read_all(void* pipe_handle, void* buf, size_t len);

    int m_slot = 0;
    bool m_is_tacgame = false;
    MessageHandler m_handler;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_connected{false};
    std::thread m_thread;
    std::mutex m_send_mtx;
    std::deque<RawMessage> m_outbox;
};

} // namespace gtmf::ipc
