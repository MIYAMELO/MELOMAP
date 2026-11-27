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

#ifndef INCLUDED_OSCPACK_OSCRECEIVEDELEMENTS_H
#define INCLUDED_OSCPACK_OSCRECEIVEDELEMENTS_H

#include <cstdint>
#include <cstddef>
#include "OscTypes.h"
#include "OscException.h"

namespace osc {

// Forward declarations
class ReceivedPacket;
class ReceivedMessage;
class ReceivedMessageArgument;
class ReceivedMessageArgumentIterator;
class ReceivedBundle;
class ReceivedBundleElement;
class ReceivedBundleElementIterator;

// Helper functions for byte order conversion
inline int32_t ToInt32(const char* p) {
    union {
        int32_t i;
        char c[4];
    } u;
    u.c[0] = p[3];
    u.c[1] = p[2];
    u.c[2] = p[1];
    u.c[3] = p[0];
    return u.i;
}

inline uint32_t ToUInt32(const char* p) {
    union {
        uint32_t i;
        char c[4];
    } u;
    u.c[0] = p[3];
    u.c[1] = p[2];
    u.c[2] = p[1];
    u.c[3] = p[0];
    return u.i;
}

inline int64_t ToInt64(const char* p) {
    union {
        int64_t i;
        char c[8];
    } u;
    u.c[0] = p[7];
    u.c[1] = p[6];
    u.c[2] = p[5];
    u.c[3] = p[4];
    u.c[4] = p[3];
    u.c[5] = p[2];
    u.c[6] = p[1];
    u.c[7] = p[0];
    return u.i;
}

inline uint64_t ToUInt64(const char* p) {
    union {
        uint64_t i;
        char c[8];
    } u;
    u.c[0] = p[7];
    u.c[1] = p[6];
    u.c[2] = p[5];
    u.c[3] = p[4];
    u.c[4] = p[3];
    u.c[5] = p[2];
    u.c[6] = p[1];
    u.c[7] = p[0];
    return u.i;
}

inline float ToFloat(const char* p) {
    union {
        float f;
        char c[4];
    } u;
    u.c[0] = p[3];
    u.c[1] = p[2];
    u.c[2] = p[1];
    u.c[3] = p[0];
    return u.f;
}

inline double ToDouble(const char* p) {
    union {
        double d;
        char c[8];
    } u;
    u.c[0] = p[7];
    u.c[1] = p[6];
    u.c[2] = p[5];
    u.c[3] = p[4];
    u.c[4] = p[3];
    u.c[5] = p[2];
    u.c[6] = p[1];
    u.c[7] = p[0];
    return u.d;
}

// Round up to next 4 byte boundary
inline size_t RoundUp4(size_t x) {
    return (x + 3) & ~((size_t)3);
}

// Received packet container
class ReceivedPacket {
    const char* contents_;
    size_t size_;
public:
    ReceivedPacket(const char* contents, size_t size)
        : contents_(contents), size_(size) {}

    const char* Contents() const { return contents_; }
    size_t Size() const { return size_; }

    bool IsMessage() const { return !IsBundle(); }
    bool IsBundle() const;
};

// Received message argument
class ReceivedMessageArgument {
    const char* typeTagPtr_;
    const char* argumentPtr_;
public:
    ReceivedMessageArgument(const char* typeTagPtr, const char* argumentPtr)
        : typeTagPtr_(typeTagPtr), argumentPtr_(argumentPtr) {}

    char TypeTag() const { return *typeTagPtr_; }

    // Type checking
    bool IsBool() const { return *typeTagPtr_ == TRUE_TYPE_TAG || *typeTagPtr_ == FALSE_TYPE_TAG; }
    bool IsNil() const { return *typeTagPtr_ == NIL_TYPE_TAG; }
    bool IsInfinitum() const { return *typeTagPtr_ == INFINITUM_TYPE_TAG; }
    bool IsInt32() const { return *typeTagPtr_ == INT32_TYPE_TAG; }
    bool IsFloat() const { return *typeTagPtr_ == FLOAT_TYPE_TAG; }
    bool IsChar() const { return *typeTagPtr_ == CHAR_TYPE_TAG; }
    bool IsRgbaColor() const { return *typeTagPtr_ == RGBA_COLOR_TYPE_TAG; }
    bool IsMidiMessage() const { return *typeTagPtr_ == MIDI_MESSAGE_TYPE_TAG; }
    bool IsInt64() const { return *typeTagPtr_ == INT64_TYPE_TAG; }
    bool IsTimeTag() const { return *typeTagPtr_ == TIME_TAG_TYPE_TAG; }
    bool IsDouble() const { return *typeTagPtr_ == DOUBLE_TYPE_TAG; }
    bool IsString() const { return *typeTagPtr_ == STRING_TYPE_TAG; }
    bool IsSymbol() const { return *typeTagPtr_ == SYMBOL_TYPE_TAG; }
    bool IsBlob() const { return *typeTagPtr_ == BLOB_TYPE_TAG; }
    bool IsArrayBegin() const { return *typeTagPtr_ == ARRAY_BEGIN_TYPE_TAG; }
    bool IsArrayEnd() const { return *typeTagPtr_ == ARRAY_END_TYPE_TAG; }

    // Value access with type checking
    bool AsBool() const;
    bool AsBoolUnchecked() const;
    int32_t AsInt32() const;
    int32_t AsInt32Unchecked() const { return ToInt32(argumentPtr_); }
    float AsFloat() const;
    float AsFloatUnchecked() const { return ToFloat(argumentPtr_); }
    char AsChar() const;
    char AsCharUnchecked() const { return (char)ToInt32(argumentPtr_); }
    RgbaColor AsRgbaColor() const;
    RgbaColor AsRgbaColorUnchecked() const;
    MidiMessage AsMidiMessage() const;
    MidiMessage AsMidiMessageUnchecked() const;
    int64_t AsInt64() const;
    int64_t AsInt64Unchecked() const { return ToInt64(argumentPtr_); }
    TimeTag AsTimeTag() const;
    TimeTag AsTimeTagUnchecked() const { return ToUInt64(argumentPtr_); }
    double AsDouble() const;
    double AsDoubleUnchecked() const { return ToDouble(argumentPtr_); }
    const char* AsString() const;
    const char* AsStringUnchecked() const { return argumentPtr_; }
    Symbol AsSymbol() const;
    Symbol AsSymbolUnchecked() const { return Symbol(argumentPtr_); }
    void AsBlob(const void*& data, size_t& size) const;
    void AsBlobUnchecked(const void*& data, size_t& size) const;
};

// Iterator for message arguments
class ReceivedMessageArgumentIterator {
    const char* typeTagPtr_;
    const char* argumentPtr_;

    void Advance();
public:
    ReceivedMessageArgumentIterator(const char* typeTagPtr, const char* argumentPtr)
        : typeTagPtr_(typeTagPtr), argumentPtr_(argumentPtr) {}

    ReceivedMessageArgumentIterator& operator++() { Advance(); return *this; }
    ReceivedMessageArgumentIterator operator++(int) {
        ReceivedMessageArgumentIterator old(*this);
        Advance();
        return old;
    }

    ReceivedMessageArgument operator*() const {
        return ReceivedMessageArgument(typeTagPtr_, argumentPtr_);
    }

    bool operator==(const ReceivedMessageArgumentIterator& rhs) const {
        return typeTagPtr_ == rhs.typeTagPtr_;
    }
    bool operator!=(const ReceivedMessageArgumentIterator& rhs) const {
        return typeTagPtr_ != rhs.typeTagPtr_;
    }

    bool IsEnd() const { return *typeTagPtr_ == '\0'; }
};

// Received message
class ReceivedMessage {
    const char* addressPattern_;
    const char* typeTagsBegin_;
    const char* typeTagsEnd_;
    const char* arguments_;
    const char* end_;

    void Init(const char* bundle, size_t size);
public:
    explicit ReceivedMessage(const ReceivedPacket& packet);
    ReceivedMessage(const char* bundle, size_t size) { Init(bundle, size); }

    const char* AddressPattern() const { return addressPattern_; }

    bool AddressPatternIsUInt32() const { return (addressPattern_[0] == '\0'); }
    uint32_t AddressPatternAsUInt32() const { return ToUInt32(addressPattern_); }

    size_t ArgumentCount() const { return typeTagsEnd_ - typeTagsBegin_; }

    const char* TypeTags() const { return typeTagsBegin_; }

    ReceivedMessageArgumentIterator ArgumentsBegin() const {
        return ReceivedMessageArgumentIterator(typeTagsBegin_, arguments_);
    }
    ReceivedMessageArgumentIterator ArgumentsEnd() const {
        return ReceivedMessageArgumentIterator(typeTagsEnd_, end_);
    }
};

// Bundle element (can be message or bundle)
class ReceivedBundleElement {
    const char* sizePtr_;
public:
    explicit ReceivedBundleElement(const char* sizePtr) : sizePtr_(sizePtr) {}

    int32_t Size() const { return ToInt32(sizePtr_); }
    const char* Contents() const { return sizePtr_ + 4; }

    bool IsMessage() const { return !IsBundle(); }
    bool IsBundle() const;
};

// Iterator for bundle elements
class ReceivedBundleElementIterator {
    const char* sizePtr_;
public:
    explicit ReceivedBundleElementIterator(const char* sizePtr) : sizePtr_(sizePtr) {}

    ReceivedBundleElementIterator& operator++() {
        sizePtr_ += ToInt32(sizePtr_) + 4;
        return *this;
    }
    ReceivedBundleElementIterator operator++(int) {
        ReceivedBundleElementIterator old(*this);
        operator++();
        return old;
    }

    ReceivedBundleElement operator*() const {
        return ReceivedBundleElement(sizePtr_);
    }

    bool operator==(const ReceivedBundleElementIterator& rhs) const {
        return sizePtr_ == rhs.sizePtr_;
    }
    bool operator!=(const ReceivedBundleElementIterator& rhs) const {
        return sizePtr_ != rhs.sizePtr_;
    }

    bool IsEnd() const { return sizePtr_ == nullptr; }
};

// Received bundle
class ReceivedBundle {
    const char* timeTag_;
    const char* begin_;
    const char* end_;

    void Init(const char* bundle, size_t size);
public:
    explicit ReceivedBundle(const ReceivedPacket& packet);
    ReceivedBundle(const char* bundle, size_t size) { Init(bundle, size); }

    TimeTag GetTimeTag() const { return ToUInt64(timeTag_); }

    size_t ElementCount() const;

    ReceivedBundleElementIterator ElementsBegin() const {
        return ReceivedBundleElementIterator(begin_);
    }
    ReceivedBundleElementIterator ElementsEnd() const {
        return ReceivedBundleElementIterator(end_);
    }
};

} // namespace osc

#endif // INCLUDED_OSCPACK_OSCRECEIVEDELEMENTS_H
