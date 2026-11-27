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

#ifndef INCLUDED_OSCPACK_UDPSOCKET_H
#define INCLUDED_OSCPACK_UDPSOCKET_H

#include <cstddef>
#include <exception>

class PacketListener;
class IpEndpointName;

class SocketException : public std::exception {
    char what_[256];
public:
    SocketException(const char* what = "socket error") noexcept;
    SocketException(const SocketException& e) noexcept;
    SocketException& operator=(const SocketException& e) noexcept;
    virtual ~SocketException() noexcept {}
    virtual const char* what() const noexcept override { return what_; }
};

class UdpSocket {
    class Implementation;
    Implementation* impl_;

    // Allow SocketReceiveMultiplexer::Implementation to access impl_
    friend class SocketReceiveMultiplexer;

public:
    // Disable copying
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    UdpSocket();
    ~UdpSocket();

    // Bind to a local endpoint for receiving
    void Bind(const IpEndpointName& localEndpoint);

    // Connect to a remote endpoint for sending
    void Connect(const IpEndpointName& remoteEndpoint);

    // Send data
    void Send(const char* data, std::size_t size);
    void SendTo(const IpEndpointName& remoteEndpoint, const char* data, std::size_t size);

    // Receive data (blocking, returns bytes received)
    std::size_t Receive(char* data, std::size_t maxSize, IpEndpointName& remoteEndpoint);

    // Get the local port bound to
    int BoundPort() const;
};

// Multiplexing receive socket for use with multiple sockets
class SocketReceiveMultiplexer {
    class Implementation;
    Implementation* impl_;

public:
    SocketReceiveMultiplexer(const SocketReceiveMultiplexer&) = delete;
    SocketReceiveMultiplexer& operator=(const SocketReceiveMultiplexer&) = delete;

    SocketReceiveMultiplexer();
    ~SocketReceiveMultiplexer();

    // Attach/detach sockets for receiving
    void AttachSocketListener(UdpSocket* socket, PacketListener* listener);
    void DetachSocketListener(UdpSocket* socket, PacketListener* listener);

    // Attach a periodic timer callback
    void AttachPeriodicTimerListener(int periodMilliseconds, class TimerListener* listener);
    void DetachPeriodicTimerListener(class TimerListener* listener);

    // Run the receive loop (blocks until Break() is called)
    void Run();
    void RunUntilSigInt();

    // Break out of the Run() loop
    void Break();

    // Async break (safe to call from signal handler)
    void AsynchronousBreak();
};

// Simple wrapper that handles a single UDP receive socket
class UdpListeningReceiveSocket {
    UdpSocket socket_;
    SocketReceiveMultiplexer mux_;
    PacketListener* listener_;

public:
    UdpListeningReceiveSocket(const UdpListeningReceiveSocket&) = delete;
    UdpListeningReceiveSocket& operator=(const UdpListeningReceiveSocket&) = delete;

    UdpListeningReceiveSocket(const IpEndpointName& localEndpoint, PacketListener* listener);
    ~UdpListeningReceiveSocket();

    // Run the receive loop
    void Run();
    void RunUntilSigInt();

    // Break out of the receive loop
    void Break();
    void AsynchronousBreak();

    // Get the bound port
    int BoundPort() const { return socket_.BoundPort(); }
};

// Timer listener interface
class TimerListener {
public:
    virtual ~TimerListener() {}
    virtual void TimerExpired() = 0;
};

#endif // INCLUDED_OSCPACK_UDPSOCKET_H
