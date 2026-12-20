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

#include "OscReceivedElements.h"
#include <cstring>

namespace osc {

// ReceivedPacket implementation
bool ReceivedPacket::IsBundle() const {
    return size_ >= 8 && std::memcmp(contents_, "#bundle\0", 8) == 0;
}

// ReceivedMessageArgument implementation
bool ReceivedMessageArgument::AsBool() const {
    if (!IsBool())
        throw WrongArgumentTypeException();
    return AsBoolUnchecked();
}

bool ReceivedMessageArgument::AsBoolUnchecked() const {
    return *typeTagPtr_ == TRUE_TYPE_TAG;
}

int32_t ReceivedMessageArgument::AsInt32() const {
    if (!IsInt32())
        throw WrongArgumentTypeException();
    return AsInt32Unchecked();
}

float ReceivedMessageArgument::AsFloat() const {
    if (!IsFloat())
        throw WrongArgumentTypeException();
    return AsFloatUnchecked();
}

char ReceivedMessageArgument::AsChar() const {
    if (!IsChar())
        throw WrongArgumentTypeException();
    return AsCharUnchecked();
}

RgbaColor ReceivedMessageArgument::AsRgbaColor() const {
    if (!IsRgbaColor())
        throw WrongArgumentTypeException();
    return AsRgbaColorUnchecked();
}

RgbaColor ReceivedMessageArgument::AsRgbaColorUnchecked() const {
    uint32_t val = ToUInt32(argumentPtr_);
    return RgbaColor((val >> 24) & 0xFF, (val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF);
}

MidiMessage ReceivedMessageArgument::AsMidiMessage() const {
    if (!IsMidiMessage())
        throw WrongArgumentTypeException();
    return AsMidiMessageUnchecked();
}

MidiMessage ReceivedMessageArgument::AsMidiMessageUnchecked() const {
    uint32_t val = ToUInt32(argumentPtr_);
    return MidiMessage((val >> 24) & 0xFF, (val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF);
}

int64_t ReceivedMessageArgument::AsInt64() const {
    if (!IsInt64())
        throw WrongArgumentTypeException();
    return AsInt64Unchecked();
}

TimeTag ReceivedMessageArgument::AsTimeTag() const {
    if (!IsTimeTag())
        throw WrongArgumentTypeException();
    return AsTimeTagUnchecked();
}

double ReceivedMessageArgument::AsDouble() const {
    if (!IsDouble())
        throw WrongArgumentTypeException();
    return AsDoubleUnchecked();
}

const char* ReceivedMessageArgument::AsString() const {
    if (!IsString())
        throw WrongArgumentTypeException();
    return AsStringUnchecked();
}

Symbol ReceivedMessageArgument::AsSymbol() const {
    if (!IsSymbol())
        throw WrongArgumentTypeException();
    return AsSymbolUnchecked();
}

void ReceivedMessageArgument::AsBlob(const void*& data, size_t& size) const {
    if (!IsBlob())
        throw WrongArgumentTypeException();
    AsBlobUnchecked(data, size);
}

void ReceivedMessageArgument::AsBlobUnchecked(const void*& data, size_t& size) const {
    size = ToUInt32(argumentPtr_);
    data = argumentPtr_ + 4;
}

// ReceivedMessageArgumentIterator implementation
void ReceivedMessageArgumentIterator::Advance() {
    switch (*typeTagPtr_++) {
        case TRUE_TYPE_TAG:
        case FALSE_TYPE_TAG:
        case NIL_TYPE_TAG:
        case INFINITUM_TYPE_TAG:
        case ARRAY_BEGIN_TYPE_TAG:
        case ARRAY_END_TYPE_TAG:
            // No argument data
            break;
        case INT32_TYPE_TAG:
        case FLOAT_TYPE_TAG:
        case CHAR_TYPE_TAG:
        case RGBA_COLOR_TYPE_TAG:
        case MIDI_MESSAGE_TYPE_TAG:
            argumentPtr_ += 4;
            break;
        case INT64_TYPE_TAG:
        case TIME_TAG_TYPE_TAG:
        case DOUBLE_TYPE_TAG:
            argumentPtr_ += 8;
            break;
        case STRING_TYPE_TAG:
        case SYMBOL_TYPE_TAG:
            argumentPtr_ += RoundUp4(std::strlen(argumentPtr_) + 1);
            break;
        case BLOB_TYPE_TAG:
            argumentPtr_ += RoundUp4(ToUInt32(argumentPtr_) + 4);
            break;
        default:
            // Unknown type - try to skip 4 bytes
            argumentPtr_ += 4;
            break;
    }
}

// ReceivedMessage implementation
void ReceivedMessage::Init(const char* message, size_t size) {
    if (size == 0)
        throw MalformedMessageException("zero length message");

    addressPattern_ = message;

    // Find end of address pattern (null terminated, padded to 4 bytes)
    const char* end = message + size;
    const char* p = message;
    while (p < end && *p != '\0') ++p;
    if (p >= end)
        throw MalformedMessageException("address pattern not null terminated");

    p = message + RoundUp4(p - message + 1);

    // Type tag string should start with ','
    if (p >= end)
        throw MalformedMessageException("missing type tag string");

    if (*p != ',')
        throw MalformedMessageException("type tag string doesn't start with ','");

    typeTagsBegin_ = p + 1;  // Skip the comma

    // Find end of type tags
    while (p < end && *p != '\0') ++p;
    if (p >= end)
        throw MalformedMessageException("type tag string not null terminated");

    typeTagsEnd_ = p;

    // Validate every argument against the packet size before anything reads it.
    // Packets come from the network, so a type tag may promise data that is not there.
    size_t offset = RoundUp4(p - message + 1);
    arguments_ = message + (offset < size ? offset : size);
    end_ = message + size;

    for (const char* tag = typeTagsBegin_; tag != typeTagsEnd_; ++tag) {
        const size_t remaining = offset < size ? size - offset : 0;
        size_t needed = 0;
        switch (*tag) {
            case TRUE_TYPE_TAG:
            case FALSE_TYPE_TAG:
            case NIL_TYPE_TAG:
            case INFINITUM_TYPE_TAG:
            case ARRAY_BEGIN_TYPE_TAG:
            case ARRAY_END_TYPE_TAG:
                break;
            case INT64_TYPE_TAG:
            case TIME_TAG_TYPE_TAG:
            case DOUBLE_TYPE_TAG:
                needed = 8;
                break;
            case STRING_TYPE_TAG:
            case SYMBOL_TYPE_TAG: {
                const void* terminator = remaining ? std::memchr(message + offset, '\0', remaining) : nullptr;
                if (!terminator)
                    throw MalformedMessageException("string argument not null terminated");
                needed = static_cast<const char*>(terminator) - (message + offset) + 1;
                break;
            }
            case BLOB_TYPE_TAG:
                if (remaining < 4)
                    throw MalformedMessageException("blob size extends past end");
                needed = 4 + static_cast<size_t>(ToUInt32(message + offset));
                break;
            default:
                needed = 4;  // same step as ReceivedMessageArgumentIterator::Advance()
                break;
        }
        if (needed > remaining)
            throw MalformedMessageException("argument extends past end");
        offset += RoundUp4(needed);
    }
}

ReceivedMessage::ReceivedMessage(const ReceivedPacket& packet) {
    Init(packet.Contents(), packet.Size());
}

// ReceivedBundleElement implementation
bool ReceivedBundleElement::IsBundle() const {
    return Size() >= 8 && std::memcmp(Contents(), "#bundle\0", 8) == 0;
}

// ReceivedBundle implementation
void ReceivedBundle::Init(const char* bundle, size_t size) {
    if (size < 16)
        throw MalformedBundleException("bundle too short");

    if (std::memcmp(bundle, "#bundle\0", 8) != 0)
        throw MalformedBundleException("invalid bundle header");

    timeTag_ = bundle + 8;
    begin_ = bundle + 16;
    end_ = bundle + size;

    // Validate bundle elements
    const char* p = begin_;
    while (p < end_) {
        if (p + 4 > end_)
            throw MalformedBundleException("bundle element size extends past end");

        int32_t elementSize = ToInt32(p);
        if (elementSize < 0 || p + 4 + elementSize > end_)
            throw MalformedBundleException("bundle element extends past end");

        p += 4 + elementSize;
    }
}

ReceivedBundle::ReceivedBundle(const ReceivedPacket& packet) {
    Init(packet.Contents(), packet.Size());
}

size_t ReceivedBundle::ElementCount() const {
    size_t count = 0;
    const char* p = begin_;
    while (p < end_) {
        ++count;
        p += ToInt32(p) + 4;
    }
    return count;
}

} // namespace osc
