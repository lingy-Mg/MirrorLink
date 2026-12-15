#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace core {
struct Socket {
    SOCKET value = INVALID_SOCKET;
    ULONGLONG deadline = 0;
    std::atomic_bool *cancel = nullptr;
    char buffer[65536];
    size_t first = 0, last = 0;
    Socket(DWORD timeout = 8000, std::atomic_bool *c = nullptr)
        : deadline(GetTickCount64() + timeout), cancel(c) {
        static const bool started = [] {
            WSADATA d;
            return WSAStartup(MAKEWORD(2, 2), &d) == 0;
        }();
        if (!started)
            throw std::runtime_error("Winsock unavailable");
        wchar_t custom[1024]{};
        auto customSize = GetEnvironmentVariableW(L"ADB_SERVER_SOCKET", custom, 1024);
        if (customSize >= 1024 || (customSize && std::wstring(custom) != L"tcp:localhost:5037" &&
                                   std::wstring(custom) != L"tcp:127.0.0.1:5037"))
            throw std::runtime_error("Custom ADB server is not supported by the local ADB socket");
        wchar_t address[256]{};
        auto addressSize = GetEnvironmentVariableW(L"ANDROID_ADB_SERVER_ADDRESS", address, 256);
        if (!customSize && addressSize &&
            (addressSize >= 256 ||
             (std::wstring(address) != L"localhost" && std::wstring(address) != L"127.0.0.1")))
            throw std::runtime_error("Non-local ADB server");
        unsigned port = 5037;
        wchar_t portText[16]{};
        auto portSize = GetEnvironmentVariableW(L"ANDROID_ADB_SERVER_PORT", portText, 16);
        if (!customSize && portSize) {
            if (portSize >= 16 ||
                std::wstring(portText).find_first_not_of(L"0123456789") != std::wstring::npos)
                throw std::runtime_error("Invalid ADB server port");
            port = std::stoul(portText);
        }
        if (port < 1 || port > 65535)
            throw std::runtime_error("Invalid ADB server port");
        value = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                           WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (value == INVALID_SOCKET)
            throw std::runtime_error("Cannot create socket");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((u_short)port);
        u_long nonblock = 1;
        try {
            if (ioctlsocket(value, FIONBIO, &nonblock))
                throw std::runtime_error("Cannot configure ADB socket");
            connect(value, (sockaddr *)&addr, sizeof(addr));
            // Only the loopback handshake is short. Keep the full response budget
            // for a running server and let DeviceSnapshot start ADB on a cold launch.
            auto responseDeadline = deadline;
            deadline = std::min(deadline, GetTickCount64() + 200);
            Wait(true);
            deadline = responseDeadline;
            int error = 0, len = sizeof(error);
            if (getsockopt(value, SOL_SOCKET, SO_ERROR, (char *)&error, &len) || error)
                throw std::runtime_error("ADB server unavailable");
            BOOL noDelay = TRUE;
            setsockopt(value, IPPROTO_TCP, TCP_NODELAY, (char *)&noDelay, sizeof(noDelay));
        } catch (...) {
            closesocket(value);
            value = INVALID_SOCKET;
            throw;
        }
    }
    ~Socket() {
        if (value != INVALID_SOCKET)
            closesocket(value);
    }
    Socket(Socket const &) = delete;
    void Wait(bool writing) {
        for (;;) {
            if (cancel && *cancel)
                throw std::runtime_error("Cancelled");
            auto now = GetTickCount64();
            if (now >= deadline)
                throw std::runtime_error("ADB operation timed out");
            fd_set fd;
            FD_ZERO(&fd);
            FD_SET(value, &fd);
            fd_set errors = fd;
            auto remaining = std::min<ULONGLONG>(deadline - now, cancel ? 30 : 500);
            timeval tv{0, static_cast<long>(remaining * 1000)};
            int n = select(0, writing ? nullptr : &fd, writing ? &fd : nullptr, &errors, &tv);
            if (n > 0 && FD_ISSET(value, &errors))
                throw std::runtime_error("ADB server unavailable");
            if (n > 0)
                return;
            if (n < 0)
                throw std::runtime_error("ADB socket error");
        }
    }
    void Send(void const *b, size_t n) {
        auto p = (char const *)b;
        while (n) {
            Wait(true);
            int sent = send(value, p, (int)std::min(n, (size_t)65536), 0);
            if (sent < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
                continue;
            if (sent <= 0)
                throw std::runtime_error("ADB send failed");
            p += sent;
            n -= sent;
        }
    }
    void Read(void *b, size_t n) {
        auto p = (char *)b;
        while (n) {
            if (cancel && *cancel)
                throw std::runtime_error("Cancelled");
            // A single recv can contain hundreds of directory records, or just
            // part of a UTF-8 name. Preserve any bytes beyond this exact read.
            if (first == last) {
                Wait(false);
                int got = recv(value, buffer, sizeof(buffer), 0);
                if (got < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
                    continue;
                if (got <= 0)
                    throw std::runtime_error("ADB connection closed");
                first = 0;
                last = got;
            }
            auto count = std::min(n, last - first);
            memcpy(p, buffer + first, count);
            p += count;
            first += count;
            n -= count;
        }
    }
    std::string Frame() {
        char len[5]{};
        Read(len, 4);
        for (int i = 0; i < 4; ++i)
            if (!isxdigit((unsigned char)len[i]))
                throw std::runtime_error("Malformed ADB length");
        auto n = strtoul(len, nullptr, 16);
        std::string b(n, 0);
        Read(b.data(), n);
        return b;
    }
    void Request(std::string const &service) {
        if (service.size() > 65535)
            throw std::runtime_error("ADB request too long");
        char h[5];
        snprintf(h, 5, "%04x", (unsigned)service.size());
        auto request = std::string(h, 4) + service;
        Send(request.data(), request.size());
        char status[4];
        Read(status, 4);
        if (memcmp(status, "OKAY", 4)) {
            auto error = Frame();
            throw std::runtime_error(error.empty() ? "ADB request failed" : error);
        }
    }
};
} // namespace core
