#pragma once

#include <queue>
#include <mutex>
#include <thread>
#include <memory>
#include <functional>
#include <atomic>
#include <future>
#include <chrono>

#include "OSCMessage.hpp"
#include "oscpack/osc/OscPacketListener.h"
#include "oscpack/osc/OscReceivedElements.h"
#include "oscpack/ip/UdpSocket.h"
#include "oscpack/ip/IpEndpointName.h"

namespace MiyaMelo {

// Thread-safe OSC receiver
class OSCReceiver : public osc::OscPacketListener {
private:
    UdpListeningReceiveSocket* listenSocket;
    std::queue<OSCMessage> messageQueue;
    std::mutex queueMutex;
    std::mutex startStopMutex;  // Protect start/stop from race conditions
    std::thread listenThread;
    std::atomic<bool> running;
    int port;

public:
    OSCReceiver() : listenSocket(nullptr), running(false), port(0) {}

    ~OSCReceiver() {
        stop();
    }

    bool start(int newPort) {
        std::lock_guard<std::mutex> lock(startStopMutex);

        if (running) {
            // Need to call stopInternal without locking again
            stopInternal();
        }

        port = newPort;

        try {
            IpEndpointName endpoint(IpEndpointName::ANY_ADDRESS, port);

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

        // AsynchronousBreak() reliably wakes Run() (oscpack uses an internal
        // break pipe created in the socket ctor, so it works even if Run() has
        // not started yet), so a plain join completes promptly.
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

    int getPort() const {
        return port;
    }

    // Called by main thread to get next message (returns false if queue empty)
    bool shift(OSCMessage* message) {
        if (!message) return false;

        std::lock_guard<std::mutex> lock(queueMutex);
        if (!messageQueue.empty()) {
            *message = messageQueue.front();
            messageQueue.pop();
            return true;
        }
        return false;
    }

    // Get queue size
    size_t queueSize() {
        std::lock_guard<std::mutex> lock(queueMutex);
        return messageQueue.size();
    }

    // Clear queue
    void clearQueue() {
        std::lock_guard<std::mutex> lock(queueMutex);
        while (!messageQueue.empty()) messageQueue.pop();
    }

protected:
    // Called by oscpack on background thread
    void ProcessMessage(const osc::ReceivedMessage& msg,
                        const IpEndpointName& endpoint) override {
        (void)endpoint;  // Unused

        OSCMessage oscMsg;
        oscMsg.setAddress(msg.AddressPattern());

        // Parse arguments
        for (osc::ReceivedMessageArgumentIterator it = msg.ArgumentsBegin(); it != msg.ArgumentsEnd(); ++it) {
            if ((*it).IsFloat()) {
                oscMsg.addFloatArg((*it).AsFloatUnchecked());
            } else if ((*it).IsInt32()) {
                oscMsg.addIntArg((*it).AsInt32Unchecked());
            } else if ((*it).IsString()) {
                oscMsg.addStringArg((*it).AsStringUnchecked());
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
            messageQueue.push(oscMsg);
        }
    }
};

} // namespace MiyaMelo
