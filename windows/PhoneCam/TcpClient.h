#pragma once
// Minimal blocking winsock client with whole-buffer send/recv helpers.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>

class TcpClient {
public:
    TcpClient() {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            throw std::runtime_error("WSAStartup failed");
    }

    ~TcpClient() {
        close();
        WSACleanup();
    }

    void connect(const std::string& host, uint16_t port) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* result = nullptr;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result) != 0)
            throw std::runtime_error("could not resolve " + host);
        SOCKET s = INVALID_SOCKET;
        for (addrinfo* ai = result; ai; ai = ai->ai_next) {
            s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (s == INVALID_SOCKET) continue;
            if (::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0) break;
            ::closesocket(s);
            s = INVALID_SOCKET;
        }
        freeaddrinfo(result);
        if (s == INVALID_SOCKET)
            throw std::runtime_error("could not connect to " + host + ":" + std::to_string(port));
        BOOL noDelay = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&noDelay), sizeof(noDelay));
        sock_ = s;
    }

    // Serialized: the UI thread sends control packets while the net thread owns recv.
    void sendAll(const void* data, size_t size) {
        std::lock_guard<std::mutex> lock(sendMutex_);
        const char* p = static_cast<const char*>(data);
        while (size > 0) {
            int n = ::send(sock_, p, static_cast<int>(size), 0);
            if (n <= 0) throw std::runtime_error("send failed");
            p += n;
            size -= static_cast<size_t>(n);
        }
    }

    void recvAll(void* data, size_t size) {
        char* p = static_cast<char*>(data);
        while (size > 0) {
            int n = ::recv(sock_, p, static_cast<int>(size), 0);
            if (n <= 0) throw std::runtime_error("connection closed");
            p += n;
            size -= static_cast<size_t>(n);
        }
    }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

private:
    SOCKET sock_ = INVALID_SOCKET;
    std::mutex sendMutex_;
};
