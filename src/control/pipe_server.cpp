#include "control/pipe_server.hpp"

#include "common/log.hpp"

#include <windows.h>
#include <sddl.h>
#include <atomic>
#include <thread>

namespace swbfvr::control {

namespace {

constexpr const wchar_t* kPipeName = LR"(\\.\pipe\swbfvr)";

std::atomic<bool> g_running{false};
std::thread g_thread;
PipeCommandHandler g_handler;

HANDLE create_local_pipe() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    SECURITY_ATTRIBUTES* sa_ptr = nullptr;
    // Allow local authenticated users (even from non-elevated PowerShell) at medium integrity
    // while PIPE_REJECT_REMOTE_CLIENTS blocks all network clients.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GRGW;;;AU)S:(ML;;NW;;;ME)", SDDL_REVISION_1, &sd, nullptr)) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        sa_ptr = &sa;
    }

    HANDLE pipe = CreateNamedPipeW(
        kPipeName,
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        32768,
        4096,
        1000,
        sa_ptr);

    if (sd != nullptr) {
        LocalFree(sd);
    }
    return pipe;
}

void server_loop() {
    while (g_running.load(std::memory_order_relaxed)) {
        HANDLE pipe = create_local_pipe();

        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }

        const BOOL connected = ConnectNamedPipe(pipe, nullptr)
            ? TRUE
            : (GetLastError() == ERROR_PIPE_CONNECTED);

        if (connected && g_running.load(std::memory_order_relaxed)) {
            char buf[2048]{};
            DWORD read_bytes = 0;
            if (ReadFile(pipe, buf, sizeof(buf) - 1, &read_bytes, nullptr) && read_bytes > 0) {
                std::string cmd(buf, read_bytes);
                while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r' || cmd.back() == '\0')) {
                    cmd.pop_back();
                }
                std::string reply = g_handler ? g_handler(cmd) : "ERROR: no handler";
                reply.push_back('\n');
                DWORD written = 0;
                WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr);
                FlushFileBuffers(pipe);
            }
        }

        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

}  // namespace

bool start_pipe_server(PipeCommandHandler handler) {
    if (g_running.exchange(true)) {
        return true;
    }
    g_handler = std::move(handler);
    g_thread = std::thread(server_loop);
    g_thread.detach();
    log::write("pipe: listening on \\\\.\\pipe\\swbfvr (local ACL)");
    return true;
}

void stop_pipe_server() {
    g_running.store(false, std::memory_order_relaxed);
}

}  // namespace swbfvr::control
