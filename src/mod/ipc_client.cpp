#include "ipc_client.h"
#include "../common/log.h"
#include <windows.h>
#include <cstdio>

namespace gtmf::ipc {

void IpcClient::start(int slot, bool is_tacgame, MessageHandler handler) {
    if (m_running.exchange(true)) return;
    m_slot = slot;
    m_is_tacgame = is_tacgame;
    m_handler = std::move(handler);
    m_thread = std::thread(&IpcClient::io_loop, this);
}

void IpcClient::stop() {
    m_running.store(false);
    if (m_thread.joinable()) m_thread.join();
}

void IpcClient::send(proto::MsgType type, const void* data, size_t len) {
    RawMessage msg;
    msg.type = type;
    if (data && len > 0) {
        const auto* p = static_cast<const uint8_t*>(data);
        msg.payload.assign(p, p + len);
    }
    std::lock_guard<std::mutex> lock(m_send_mtx);
    if (m_outbox.size() > 4096) {
        LOG_WARN("IpcClient outbox overflow, dropping oldest message");
        m_outbox.pop_front();
    }
    m_outbox.push_back(std::move(msg));
}

void IpcClient::flush_outbox(uint32_t timeout_ms) {
    uint64_t start = GetTickCount64();
    while (m_connected.load() && (GetTickCount64() - start) < timeout_ms) {
        {
            std::lock_guard<std::mutex> lock(m_send_mtx);
            if (m_outbox.empty()) break;
        }
        Sleep(5);
    }
}

bool IpcClient::write_all(void* h, const void* buf, size_t len) {
    const auto* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(h), p + sent, static_cast<DWORD>(len - sent), &written, nullptr)) {
            return false;
        }
        if (written == 0) return false;
        sent += written;
    }
    return true;
}

bool IpcClient::read_all(void* h, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < len) {
        DWORD rd = 0;
        if (!ReadFile(static_cast<HANDLE>(h), p + got, static_cast<DWORD>(len - got), &rd, nullptr)) {
            return false;
        }
        if (rd == 0) return false;
        got += rd;
    }
    return true;
}

void IpcClient::io_loop() {
    char pipe_name[128];
    snprintf(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\gtmf_coop_%d", m_slot);
    LOG_INFO("IpcClient targeting %s (tacgame=%d)", pipe_name, m_is_tacgame ? 1 : 0);

    while (m_running.load()) {
        HANDLE h = CreateFileA(
            pipe_name,
            GENERIC_READ | GENERIC_WRITE,
            0, nullptr, OPEN_EXISTING, 0, nullptr);

        if (h == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }

        m_connected.store(true);
        LOG_INFO("IpcClient connected to bridge pipe %s", pipe_name);

        // Immediately announce our process role
        proto::ProcessAttachedPayload attach{};
        attach.pid = GetCurrentProcessId();
        attach.is_tacgame = m_is_tacgame ? 1 : 0;
        send(proto::MsgType::ProcessAttached, &attach, sizeof(attach));

        bool ok = true;
        while (m_running.load() && ok) {
            // 1. Flush outgoing messages
            for (;;) {
                RawMessage out;
                {
                    std::lock_guard<std::mutex> lock(m_send_mtx);
                    if (m_outbox.empty()) break;
                    out = std::move(m_outbox.front());
                    m_outbox.pop_front();
                }
                proto::PacketHeader hdr{};
                hdr.magic = proto::MAGIC;
                hdr.type = static_cast<uint16_t>(out.type);
                hdr.flags = 0;
                hdr.payload_size = static_cast<uint32_t>(out.payload.size());
                if (!write_all(h, &hdr, sizeof(hdr))) { ok = false; break; }
                if (!out.payload.empty() && !write_all(h, out.payload.data(), out.payload.size())) {
                    ok = false; break;
                }
            }
            if (!ok) break;

            // 2. Poll incoming messages non-blockingly using PeekNamedPipe
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
                ok = false;
                break;
            }
            if (avail >= sizeof(proto::PacketHeader)) {
                proto::PacketHeader hdr{};
                if (!read_all(h, &hdr, sizeof(hdr))) { ok = false; break; }
                if (hdr.magic != proto::MAGIC || hdr.payload_size > 16 * 1024 * 1024) {
                    LOG_ERROR("IpcClient bad header magic=0x%08X size=%u", hdr.magic, hdr.payload_size);
                    ok = false;
                    break;
                }
                std::vector<uint8_t> body(hdr.payload_size);
                if (hdr.payload_size > 0 && !read_all(h, body.data(), body.size())) {
                    ok = false; break;
                }
                if (m_handler) {
                    m_handler(static_cast<proto::MsgType>(hdr.type), body.data(), body.size());
                }
            } else {
                Sleep(2); // 2ms poll keeps latency ultra-low without burning CPU
            }
        }

        m_connected.store(false);
        CloseHandle(h);
        LOG_WARN("IpcClient disconnected from bridge pipe %s", pipe_name);
        if (m_running.load()) Sleep(500);
    }
}

} // namespace gtmf::ipc
