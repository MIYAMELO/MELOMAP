/*
    oscpack -- Open Sound Control (OSC) packet manipulation library
    http://www.rossbencina.com/code/oscpack

    Copyright (c) 2004-2013 Ross Bencina <rossb@audiomulch.com>

    Permission is hereby granted, free of charge, to any person obtaining
    a copy of this software and associated documentation files
    (the "Software"), to deal in the Software without restriction,
    including without limitation the rights to use, copy, modify, merge,
    publish, distribute, sublicense, and/or sell copies of the Software,
    and to permit persons to whom the Software is furnished to do so,
    subject to the following conditions:

    The above copyright notice and this permission notice shall be
    included in all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
    EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
    IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR
    ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
    CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
    WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#include "../UdpSocket.h"
#include "../IpEndpointName.h"
#include "../PacketListener.h"

#include <cstring>
#include <cstdio>
#include <cassert>
#include <csignal>
#include <vector>
#include <algorithm>
#include <atomic>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

// SocketException implementation
SocketException::SocketException(const char* what) noexcept {
    std::strncpy(what_, what, 255);
    what_[255] = '\0';
}

SocketException::SocketException(const SocketException& e) noexcept {
    std::strncpy(what_, e.what_, 255);
    what_[255] = '\0';
}

SocketException& SocketException::operator=(const SocketException& e) noexcept {
    std::strncpy(what_, e.what_, 255);
    what_[255] = '\0';
    return *this;
}

// Helper to convert IpEndpointName to sockaddr_in
static void MakeSockAddr(sockaddr_in* addr, const IpEndpointName& endpoint) {
    std::memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = htonl(endpoint.address());
    addr->sin_port = htons(endpoint.port());
}

// Helper to convert sockaddr_in to IpEndpointName
static IpEndpointName MakeEndpointName(const sockaddr_in& addr) {
    return IpEndpointName(ntohl(addr.sin_addr.s_addr), ntohs(addr.sin_port));
}

// UdpSocket::Implementation
class UdpSocket::Implementation {
public:
    int socket_;
    bool isBound_;
    bool isConnected_;
    int boundPort_;

    Implementation()
        : socket_(-1), isBound_(false), isConnected_(false), boundPort_(0) {
        socket_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (socket_ == -1)
            throw SocketException("couldn't create socket");

        // Allow reuse of address and port (SO_REUSEPORT prevents EADDRINUSE on quick restart)
        int on = 1;
        setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#ifdef SO_REUSEPORT
        setsockopt(socket_, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
#endif
    }

    ~Implementation() {
        if (socket_ != -1)
            close(socket_);
    }

    void Bind(const IpEndpointName& localEndpoint) {
        sockaddr_in addr;
        MakeSockAddr(&addr, localEndpoint);

        if (bind(socket_, (sockaddr*)&addr, sizeof(addr)) == -1)
            throw SocketException("couldn't bind socket");

        isBound_ = true;

        // Get the actual bound port (in case port 0 was specified)
        socklen_t len = sizeof(addr);
        if (getsockname(socket_, (sockaddr*)&addr, &len) == -1)
            throw SocketException("couldn't get socket name");

        boundPort_ = ntohs(addr.sin_port);
    }

    void Connect(const IpEndpointName& remoteEndpoint) {
        sockaddr_in addr;
        MakeSockAddr(&addr, remoteEndpoint);

        if (connect(socket_, (sockaddr*)&addr, sizeof(addr)) == -1)
            throw SocketException("couldn't connect socket");

        isConnected_ = true;
    }

    void Send(const char* data, std::size_t size) {
        if (send(socket_, data, size, 0) == -1)
            throw SocketException("send failed");
    }

    void SendTo(const IpEndpointName& remoteEndpoint, const char* data, std::size_t size) {
        sockaddr_in addr;
        MakeSockAddr(&addr, remoteEndpoint);

        if (sendto(socket_, data, size, 0, (sockaddr*)&addr, sizeof(addr)) == -1)
            throw SocketException("sendto failed");
    }

    std::size_t Receive(char* data, std::size_t maxSize, IpEndpointName& remoteEndpoint) {
        sockaddr_in addr;
        socklen_t addrLen = sizeof(addr);

        ssize_t result = recvfrom(socket_, data, maxSize, 0, (sockaddr*)&addr, &addrLen);
        if (result == -1)
            return 0;

        remoteEndpoint = MakeEndpointName(addr);
        return static_cast<std::size_t>(result);
    }
};

UdpSocket::UdpSocket() : impl_(new Implementation()) {}
UdpSocket::~UdpSocket() { delete impl_; }

void UdpSocket::Bind(const IpEndpointName& localEndpoint) {
    impl_->Bind(localEndpoint);
}

void UdpSocket::Connect(const IpEndpointName& remoteEndpoint) {
    impl_->Connect(remoteEndpoint);
}

void UdpSocket::Send(const char* data, std::size_t size) {
    impl_->Send(data, size);
}

void UdpSocket::SendTo(const IpEndpointName& remoteEndpoint, const char* data, std::size_t size) {
    impl_->SendTo(remoteEndpoint, data, size);
}

std::size_t UdpSocket::Receive(char* data, std::size_t maxSize, IpEndpointName& remoteEndpoint) {
    return impl_->Receive(data, maxSize, remoteEndpoint);
}

int UdpSocket::BoundPort() const {
    return impl_->boundPort_;
}

// SocketReceiveMultiplexer::Implementation
class SocketReceiveMultiplexer::Implementation {
public:
    std::vector<std::pair<UdpSocket*, PacketListener*>> socketListeners_;
    std::vector<std::pair<int, TimerListener*>> timerListeners_;
    std::atomic<bool> break_;

    Implementation() : break_(false) {}

    void AttachSocketListener(UdpSocket* socket, PacketListener* listener) {
        socketListeners_.push_back(std::make_pair(socket, listener));
    }

    void DetachSocketListener(UdpSocket* socket, PacketListener* listener) {
        auto it = std::find(socketListeners_.begin(), socketListeners_.end(),
                           std::make_pair(socket, listener));
        if (it != socketListeners_.end())
            socketListeners_.erase(it);
    }

    void AttachPeriodicTimerListener(int periodMilliseconds, TimerListener* listener) {
        timerListeners_.push_back(std::make_pair(periodMilliseconds, listener));
    }

    void DetachPeriodicTimerListener(TimerListener* listener) {
        for (auto it = timerListeners_.begin(); it != timerListeners_.end(); ++it) {
            if (it->second == listener) {
                timerListeners_.erase(it);
                return;
            }
        }
    }

    void Run() {
        const int bufferSize = 65536;
        char buffer[bufferSize];

        // break_ is deliberately not reset here: AsynchronousBreak() may already have
        // been called between thread creation and Run(), and must not be lost.
        while (!break_) {
            fd_set readfds;
            FD_ZERO(&readfds);

            int maxfd = 0;
            for (const auto& sl : socketListeners_) {
                int fd = sl.first->impl_->socket_;
                if (fd < 0 || fd >= FD_SETSIZE)  // FD_SET would write past the fd_set
                    throw SocketException("socket descriptor out of range for select()");
                FD_SET(fd, &readfds);
                if (fd > maxfd) maxfd = fd;
            }

            // Find minimum timer period
            int timeoutMs = 1000;  // Default 1 second timeout
            for (const auto& tl : timerListeners_) {
                if (tl.first < timeoutMs)
                    timeoutMs = tl.first;
            }

            timeval timeout;
            timeout.tv_sec = timeoutMs / 1000;
            timeout.tv_usec = (timeoutMs % 1000) * 1000;

            int result = select(maxfd + 1, &readfds, nullptr, nullptr, &timeout);

            if (result > 0) {
                for (const auto& sl : socketListeners_) {
                    int fd = sl.first->impl_->socket_;
                    if (FD_ISSET(fd, &readfds)) {
                        IpEndpointName remoteEndpoint;
                        std::size_t size = sl.first->Receive(buffer, bufferSize, remoteEndpoint);
                        if (size > 0) {
                            sl.second->ProcessPacket(buffer, static_cast<int>(size), remoteEndpoint);
                        }
                    }
                }
            }

            // Fire timer callbacks
            for (const auto& tl : timerListeners_) {
                tl.second->TimerExpired();
            }
        }
    }

    void Break() {
        break_ = true;
    }

    void AsynchronousBreak() {
        break_ = true;
    }
};

SocketReceiveMultiplexer::SocketReceiveMultiplexer() : impl_(new Implementation()) {}
SocketReceiveMultiplexer::~SocketReceiveMultiplexer() { delete impl_; }

void SocketReceiveMultiplexer::AttachSocketListener(UdpSocket* socket, PacketListener* listener) {
    impl_->AttachSocketListener(socket, listener);
}

void SocketReceiveMultiplexer::DetachSocketListener(UdpSocket* socket, PacketListener* listener) {
    impl_->DetachSocketListener(socket, listener);
}

void SocketReceiveMultiplexer::AttachPeriodicTimerListener(int periodMilliseconds, TimerListener* listener) {
    impl_->AttachPeriodicTimerListener(periodMilliseconds, listener);
}

void SocketReceiveMultiplexer::DetachPeriodicTimerListener(TimerListener* listener) {
    impl_->DetachPeriodicTimerListener(listener);
}

void SocketReceiveMultiplexer::Run() {
    impl_->Run();
}

void SocketReceiveMultiplexer::RunUntilSigInt() {
    // Simple implementation - just run
    impl_->Run();
}

void SocketReceiveMultiplexer::Break() {
    impl_->Break();
}

void SocketReceiveMultiplexer::AsynchronousBreak() {
    impl_->AsynchronousBreak();
}

// UdpListeningReceiveSocket implementation
UdpListeningReceiveSocket::UdpListeningReceiveSocket(const IpEndpointName& localEndpoint, PacketListener* listener)
    : listener_(listener) {
    socket_.Bind(localEndpoint);
    mux_.AttachSocketListener(&socket_, listener_);
}

UdpListeningReceiveSocket::~UdpListeningReceiveSocket() {
    mux_.DetachSocketListener(&socket_, listener_);
}

void UdpListeningReceiveSocket::Run() {
    mux_.Run();
}

void UdpListeningReceiveSocket::RunUntilSigInt() {
    mux_.RunUntilSigInt();
}

void UdpListeningReceiveSocket::Break() {
    mux_.Break();
}

void UdpListeningReceiveSocket::AsynchronousBreak() {
    mux_.AsynchronousBreak();
}
