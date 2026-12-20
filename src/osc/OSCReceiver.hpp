#pragma once

#include <queue>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstring>
#include <string>

#include "OSCMessage.hpp"
#include "oscpack/osc/OscPacketListener.h"
#include "oscpack/osc/OscReceivedElements.h"
#include "oscpack/ip/UdpSocket.h"
#include "oscpack/ip/IpEndpointName.h"

namespace MiyaMelo {

// Thread-safe OSC receiver
class OSCReceiver : public osc::OscPacketListener {
private:
    // Limits for data arriving from the network. They are far above normal use
    // and keep a flood or an oversized packet from exhausting memory.
    static const size_t MAX_QUEUED_MESSAGES = 16384;
    static const size_t MAX_ADDRESS_LENGTH = 1024;
    static const size_t MAX_ARGS = 16;
    static const size_t MAX_STRING_LENGTH = 128;

    UdpListeningReceiveSocket* listenSocket;
    std::queue<OSCMessage> messageQueue;
    std::mutex queueMutex;
    std::mutex startStopMutex;  // Protect start/stop from race conditions
    std::thread listenThread;
    std::atomic<bool> running;

public:
    OSCReceiver() : listenSocket(nullptr), running(false) {}

    ~OSCReceiver() {
        stop();
    }

    // loopbackOnly: accept messages from this computer only
    bool start(int port, bool loopbackOnly) {
        std::lock_guard<std::mutex> lock(startStopMutex);

        if (running) {
            // Need to call stopInternal without locking again
            stopInternal();
        }

        try {
            const uint32_t LOOPBACK_ADDRESS = 0x7F000001;  // 127.0.0.1
            const uint32_t anyAddress = IpEndpointName::ANY_ADDRESS;
            IpEndpointName endpoint(loopbackOnly ? LOOPBACK_ADDRESS : anyAddress, port);

            // Create socket on main thread
            listenSocket = new UdpListeningReceiveSocket(endpoint, this);

            running = true;

            // Start listener thread
            listenThread = std::thread([this]() {
                try {
                    listenSocket->Run();
                } catch (...) {
                    // Catch all exceptions - don't crash
                }
                running = false;
            });

            return true;

        } catch (const std::exception& e) {
            WARN("[MELOMAP] OSCReceiver::start bind failed on port %d: %s", port, e.what());
            running = false;
            if (listenSocket) {
                delete listenSocket;
                listenSocket = nullptr;
            }
            return false;
        } catch (...) {
            WARN("[MELOMAP] OSCReceiver::start bind failed on port %d: unknown exception", port);
            // Catch any other exceptions
            running = false;
            if (listenSocket) {
                delete listenSocket;
                listenSocket = nullptr;
            }
            return false;
        }
    }

    void stop() {
        std::lock_guard<std::mutex> lock(startStopMutex);
        stopInternal();
    }

private:
    // Internal stop without locking (called from start() which already holds the lock)
    void stopInternal() {
        // Set running to false FIRST to signal thread to stop
        running = false;

        if (listenSocket) {
            listenSocket->AsynchronousBreak();
        }

        // Run() checks the break flag at least once per second and never resets
        // it, so a plain join always completes, even if Run() has not started yet.
        //
        // NOTE: do NOT reintroduce the std::async + wait_for + detach pattern.
        // ~future() blocks until the async task (listenThread.join()) finishes,
        // and detaching a thread while it is being joined is UB — this caused a
        // hard hang on patch load / Cmd+Q (see crash log 2026-06-22).
        if (listenThread.joinable()) {
            listenThread.join();
        }

        if (listenSocket) {
            delete listenSocket;
            listenSocket = nullptr;
        }
    }

public:

    bool isRunning() const {
        return running;
    }

    // Called by main thread to get next message (returns false if queue empty)
    bool shift(OSCMessage* message) {
        if (!message) return false;

        std::lock_guard<std::mutex> lock(queueMutex);
        if (!messageQueue.empty()) {
            *message = std::move(messageQueue.front());
            messageQueue.pop();
            return true;
        }
        return false;
    }

    // Number of messages waiting
    size_t queueSize() {
        std::lock_guard<std::mutex> lock(queueMutex);
        return messageQueue.size();
    }

protected:
    // Called by oscpack on background thread
    void ProcessMessage(const osc::ReceivedMessage& msg,
                        const IpEndpointName& endpoint) override {
        (void)endpoint;  // Unused

        if (std::strlen(msg.AddressPattern()) > MAX_ADDRESS_LENGTH) return;

        OSCMessage oscMsg;
        oscMsg.setAddress(msg.AddressPattern());

        // Parse arguments
        for (osc::ReceivedMessageArgumentIterator it = msg.ArgumentsBegin(); it != msg.ArgumentsEnd(); ++it) {
            if (oscMsg.getNumArgs() >= MAX_ARGS) break;
            if ((*it).IsFloat()) {
                oscMsg.addFloatArg((*it).AsFloatUnchecked());
            } else if ((*it).IsInt32()) {
                oscMsg.addIntArg((*it).AsInt32Unchecked());
            } else if ((*it).IsString()) {
                oscMsg.addStringArg(std::string((*it).AsStringUnchecked()).substr(0, MAX_STRING_LENGTH));
            } else if ((*it).IsDouble()) {
                oscMsg.addFloatArg(static_cast<float>((*it).AsDoubleUnchecked()));
            } else if ((*it).IsInt64()) {
                oscMsg.addIntArg(static_cast<int32_t>((*it).AsInt64Unchecked()));
            } else if ((*it).IsBool()) {
                oscMsg.addIntArg((*it).AsBoolUnchecked() ? 1 : 0);
            }
            // Ignore other types (blobs, etc.)
        }

        // Thread-safe queue push
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            if (messageQueue.size() >= MAX_QUEUED_MESSAGES) messageQueue.pop();  // keep the newest
            messageQueue.push(std::move(oscMsg));
        }
    }
};

} // namespace MiyaMelo
