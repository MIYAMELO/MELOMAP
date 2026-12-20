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

#ifndef INCLUDED_OSCPACK_OSCPACKETLISTENER_H
#define INCLUDED_OSCPACK_OSCPACKETLISTENER_H

#include "OscReceivedElements.h"
#include "../ip/PacketListener.h"
#include "../ip/IpEndpointName.h"

namespace osc {

class OscPacketListener : public PacketListener {
protected:
    virtual void ProcessMessage(const osc::ReceivedMessage& m,
                                const IpEndpointName& remoteEndpoint) = 0;

    // Bundles may be nested. The depth limit keeps a hostile packet from
    // exhausting the listener thread's stack.
    static const int MAX_BUNDLE_DEPTH = 16;

    virtual void ProcessBundle(const osc::ReceivedBundle& b,
                               const IpEndpointName& remoteEndpoint, int depth = 0) {
        if (depth >= MAX_BUNDLE_DEPTH)
            throw MalformedBundleException("bundles nested too deeply");

        // Default implementation: iterate through bundle elements
        for (auto it = b.ElementsBegin(); it != b.ElementsEnd(); ++it) {
            if ((*it).IsBundle()) {
                ProcessBundle(ReceivedBundle((*it).Contents(), (*it).Size()), remoteEndpoint, depth + 1);
            } else {
                ProcessMessage(ReceivedMessage((*it).Contents(), (*it).Size()), remoteEndpoint);
            }
        }
    }

public:
    virtual void ProcessPacket(const char* data, int size,
                               const IpEndpointName& remoteEndpoint) override {
        try {
            ReceivedPacket p(data, size);
            if (p.IsBundle()) {
                ProcessBundle(ReceivedBundle(p), remoteEndpoint);
            } else {
                ProcessMessage(ReceivedMessage(p), remoteEndpoint);
            }
        } catch (const osc::Exception& e) {
            // Silently ignore malformed packets
            (void)e;
        }
    }
};

} // namespace osc

#endif // INCLUDED_OSCPACK_OSCPACKETLISTENER_H
