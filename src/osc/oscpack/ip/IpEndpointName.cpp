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

#include "IpEndpointName.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

uint32_t IpAddressFromString(const char* s) {
    uint32_t a, b, c, d;
    if (std::sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) == 4
        && a <= 255 && b <= 255 && c <= 255 && d <= 255) {
        return (a << 24) | (b << 16) | (c << 8) | d;
    }
    return 0;
}

IpEndpointName::IpEndpointName(const char* addressName, int port)
    : address_(ANY_ADDRESS), port_(port) {
    if (addressName && addressName[0] != '\0') {
        address_ = IpAddressFromString(addressName);
    }
}

void IpEndpointName::AddressAsString(char* s) const {
    std::snprintf(s, 16, "%u.%u.%u.%u",
        (address_ >> 24) & 0xFF,
        (address_ >> 16) & 0xFF,
        (address_ >> 8) & 0xFF,
        address_ & 0xFF);
}

void IpEndpointName::AddressAndPortAsString(char* s) const {
    std::snprintf(s, 24, "%u.%u.%u.%u:%d",
        (address_ >> 24) & 0xFF,
        (address_ >> 16) & 0xFF,
        (address_ >> 8) & 0xFF,
        address_ & 0xFF,
        port_);
}
