#include "AdbSocket.h"
#include "CastInput.h"
#include <array>
#include <string_view>

namespace core {
namespace {
constexpr std::array KeyNames{"KEYCODE_BACK", "KEYCODE_HOME", "KEYCODE_APP_SWITCH",
                              "KEYCODE_VOLUME_UP", "KEYCODE_VOLUME_DOWN"};
constexpr size_t MaxBurst = 8;
constexpr DWORD ConnectTimeout = 500;
constexpr DWORD ReplyTimeout = 1500;
constexpr DWORD MaxQueueAge = 750;

// The command is constant. The only data sent on stdin is a whitelisted key name.
// Keep stdin for the loop, including on systems where input is a Java wrapper.
constexpr char KeyService[] =
    "shell,v2,raw:set -- input keyevent; "
    "case \"$(cmd input help </dev/null 2>/dev/null)\" in "
    "*keyevent*--async*) set -- cmd input keyevent --async;; esac; "
    "printf R; while IFS= read -r key; do "
    "\"$@\" \"$key\" </dev/null >/dev/null 2>&1 && printf K || printf E; done";

// shell v2: stream id followed by a little-endian uint32 length and the payload.
constexpr std::array<char, 6> Ready{1, 1, 0, 0, 0, 'R'};

// adbd can merge several printf calls into a single stdout packet. TCP can
// independently split headers and payloads across reads.
struct KeyReplies {
    std::array<unsigned char, 5> header{};
    size_t filled = 0, remaining = 0;
    bool Consume(unsigned char byte, size_t outstanding) {
        if (remaining) {
            if (byte != 'K')
                throw std::runtime_error("Key rejected");
            --remaining;
            return true;
        }
        header[filled++] = byte;
        if (filled == header.size()) {
            filled = 0;
            if (header[0] != 1 || !header[1] || header[1] > outstanding || header[2] || header[3] ||
                header[4])
                throw std::runtime_error("Unexpected ADB key reply");
            remaining = header[1];
        }
        return false;
    }
};

std::unique_ptr<Socket> OpenKeys(std::wstring const &serial, std::atomic_bool &stopped,
                                 HANDLE readable) {
    auto socket = std::make_unique<Socket>(ConnectTimeout, &stopped);
    socket->Request("host:transport:" + Utf8(serial));
    socket->Request(KeyService);
    std::array<char, 6> reply{};
    socket->Read(reply.data(), reply.size());
    if (reply != Ready || socket->first != socket->last)
        throw std::runtime_error("ADB key service unavailable");
    ResetEvent(readable);
    if (WSAEventSelect(socket->value, readable, FD_READ | FD_CLOSE))
        throw std::runtime_error("Cannot monitor ADB key replies");
    return socket;
}

void WriteKey(Socket &socket, std::string_view key) {
    std::array<char, 64> message{};
    if (key.size() + 6 > message.size())
        throw std::runtime_error("Invalid key length");
    message[1] = static_cast<char>(key.size() + 1);
    memcpy(message.data() + 5, key.data(), key.size());
    message[5 + key.size()] = '\n';
    socket.deadline = GetTickCount64() + MaxQueueAge;
    socket.Send(message.data(), key.size() + 6);
}
} // namespace

CastInput::CastInput()
    : wake(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      readable(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

CastInput::~CastInput() {
    if (wake)
        CloseHandle(wake);
    if (readable)
        CloseHandle(readable);
}

bool CastInput::Post(CastAction action) {
    if (!wake || stopped || static_cast<size_t>(action) >= KeyNames.size())
        return false;
    {
        std::lock_guard lock(mutex);
        if (keys.size() >= MaxBurst)
            return false;
        keys.push_back({action, GetTickCount64()});
    }
    return SetEvent(wake) != FALSE;
}

void CastInput::Stop() {
    stopped = true;
    if (wake)
        SetEvent(wake);
}

void CastInput::Run(Session const &session, std::wstring const &serial,
                    std::function<void(bool)> const &status) {
    if (!wake || serial.empty() || !session.running() || stopped)
        return;
    std::unique_ptr<Socket> socket;
    bool legacy = !readable, healthy = true;
    auto report = [&](bool ok) {
        if (healthy != ok && !stopped) {
            healthy = ok;
            status(ok);
        }
    };
    auto prepare = [&] {
        if (legacy || socket)
            return;
        try {
            socket = OpenKeys(serial, stopped, readable);
        } catch (std::exception const &) {
            // Only fall back before sending a key. Never replay an ambiguous write.
            legacy = true;
        }
    };
    prepare();
    HANDLE connected[]{session.process, readable, wake};
    HANDLE idle[]{session.process, wake};
    KeyReplies replies;
    size_t outstanding = 0;
    ULONGLONG deadline = 0;
    while (!stopped && session.running()) {
        auto now = GetTickCount64();
        DWORD wait =
            outstanding ? static_cast<DWORD>(deadline > now ? deadline - now : 0) : INFINITE;
        // An idle cast consumes no CPU. Both the socket and new clicks wake the same worker.
        auto event = socket ? WaitForMultipleObjects(3, connected, FALSE, wait)
                            : WaitForMultipleObjects(2, idle, FALSE, wait);
        if (stopped || !session.running() || event == WAIT_FAILED)
            break;
        try {
            if (event == WAIT_TIMEOUT || (outstanding && GetTickCount64() >= deadline))
                throw std::runtime_error("Missing key acknowledgement");
            if (socket && event == WAIT_OBJECT_0 + 1) {
                WSANETWORKEVENTS net{};
                if (WSAEnumNetworkEvents(socket->value, readable, &net))
                    throw std::runtime_error("ADB key socket failed");
                if (net.lNetworkEvents & FD_READ) {
                    // ACKs can be fragmented or coalesced. Never wait for the rest of a
                    // partial reply while the user is pressing another button.
                    char bytes[MaxBurst * 6];
                    int n = recv(socket->value, bytes, sizeof(bytes), 0);
                    if (!n || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK))
                        throw std::runtime_error("ADB key socket closed");
                    for (int i = 0; i < n; ++i) {
                        if (replies.Consume(bytes[i], outstanding)) {
                            --outstanding;
                            deadline = GetTickCount64() + ReplyTimeout;
                            report(true);
                        }
                    }
                }
                if (net.lNetworkEvents & FD_CLOSE) {
                    if (outstanding)
                        throw std::runtime_error("ADB key reply lost");
                    socket.reset();
                    replies = {};
                }
            }
            while (outstanding < MaxBurst && !stopped && session.running()) {
                Pending key;
                {
                    std::lock_guard lock(mutex);
                    if (keys.empty())
                        break;
                    key = keys.front();
                    keys.pop_front();
                }
                prepare();
                if (stopped || !session.running())
                    return;
                if (GetTickCount64() - key.time > MaxQueueAge)
                    throw std::runtime_error("Expired key");
                auto name = KeyNames[static_cast<size_t>(key.action)];
                if (socket) {
                    WriteKey(*socket, name);
                    if (++outstanding == 1)
                        deadline = GetTickCount64() + ReplyTimeout;
                } else if (core::Run(session.adb,
                                     {L"-s", serial, L"shell", L"input", L"keyevent", Utf8(name)},
                                     ReplyTimeout, &stopped)
                               .ok()) {
                    report(true);
                } else {
                    throw std::runtime_error("ADB key command failed");
                }
            }
        } catch (std::exception const &) {
            socket.reset();
            outstanding = 0;
            replies = {};
            {
                std::lock_guard lock(mutex);
                keys.clear();
            }
            report(false);
        }
    }
}
} // namespace core
