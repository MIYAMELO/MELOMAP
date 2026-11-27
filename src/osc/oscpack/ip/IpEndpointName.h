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

#ifndef INCLUDED_OSCPACK_IPENDPOINTNAME_H
#define INCLUDED_OSCPACK_IPENDPOINTNAME_H

#include <cstdint>

class IpEndpointName {
public:
    static const uint32_t ANY_ADDRESS = 0;
    static const int ANY_PORT = 0;

    IpEndpointName()
        : address_(ANY_ADDRESS), port_(ANY_PORT) {}

    IpEndpointName(int port)
        : address_(ANY_ADDRESS), port_(port) {}

    IpEndpointName(uint32_t address, int port)
        : address_(address), port_(port) {}

    IpEndpointName(const char* addressName, int port = ANY_PORT);

    // Accessors
    uint32_t address() const { return address_; }
    void address(uint32_t x) { address_ = x; }

    int port() const { return port_; }
    void port(int x) { port_ = x; }

    // Get address as dot-separated string (e.g., "192.168.1.1")
    // Buffer must be at least 16 bytes
    void AddressAsString(char* s) const;

    // Get address and port as string (e.g., "192.168.1.1:8000")
    // Buffer must be at least 24 bytes
    void AddressAndPortAsString(char* s) const;

private:
    uint32_t address_;
    int port_;
};

// Parse dot-separated address string to uint32
uint32_t IpAddressFromString(const char* s);

#endif // INCLUDED_OSCPACK_IPENDPOINTNAME_H
