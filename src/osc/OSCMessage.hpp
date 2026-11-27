#pragma once

#include <string>
#include <vector>
#include "oscpack/osc/OscTypes.h"

namespace MiyaMelo {

// Container for a parsed OSC message
// Using simple struct for C++11 compatibility (no std::variant)
struct OSCMessage {
    std::string address;

    // Arguments can be float, int32, or string
    struct Arg {
        char typeTag;
        float floatValue;
        int32_t intValue;
        std::string stringValue;

        Arg() : typeTag('\0'), floatValue(0.0f), intValue(0) {}

        static Arg fromFloat(float f) {
            Arg a;
            a.typeTag = osc::FLOAT_TYPE_TAG;
            a.floatValue = f;
            return a;
        }

        static Arg fromInt(int32_t i) {
            Arg a;
            a.typeTag = osc::INT32_TYPE_TAG;
            a.intValue = i;
            return a;
        }

        static Arg fromString(const std::string& s) {
            Arg a;
            a.typeTag = osc::STRING_TYPE_TAG;
            a.stringValue = s;
            return a;
        }
    };

    std::vector<Arg> args;

    OSCMessage() {}

    void setAddress(const std::string& addr) { address = addr; }
    void setAddress(const char* addr) { address = addr; }

    const std::string& getAddress() const { return address; }

    void addFloatArg(float f) { args.push_back(Arg::fromFloat(f)); }
    void addIntArg(int32_t i) { args.push_back(Arg::fromInt(i)); }
    void addStringArg(const std::string& s) { args.push_back(Arg::fromString(s)); }

    size_t getNumArgs() const { return args.size(); }

    char getArgType(size_t index) const {
        if (index < args.size()) return args[index].typeTag;
        return '\0';
    }

    float getArgAsFloat(size_t index) const {
        if (index < args.size()) {
            if (args[index].typeTag == osc::FLOAT_TYPE_TAG) return args[index].floatValue;
            if (args[index].typeTag == osc::INT32_TYPE_TAG) return static_cast<float>(args[index].intValue);
        }
        return 0.0f;
    }

    int32_t getArgAsInt(size_t index) const {
        if (index < args.size()) {
            if (args[index].typeTag == osc::INT32_TYPE_TAG) return args[index].intValue;
            if (args[index].typeTag == osc::FLOAT_TYPE_TAG) return static_cast<int32_t>(args[index].floatValue);
        }
        return 0;
    }

    std::string getArgAsString(size_t index) const {
        if (index < args.size()) {
            if (args[index].typeTag == osc::STRING_TYPE_TAG) return args[index].stringValue;
        }
        return "";
    }

    void clear() {
        address.clear();
        args.clear();
    }
};

} // namespace MiyaMelo
