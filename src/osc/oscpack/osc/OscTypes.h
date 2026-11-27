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

#ifndef INCLUDED_OSCPACK_OSCTYPES_H
#define INCLUDED_OSCPACK_OSCTYPES_H

#include <cstdint>

namespace osc {

// OSC type tags
enum TypeTagValues {
    TRUE_TYPE_TAG = 'T',
    FALSE_TYPE_TAG = 'F',
    NIL_TYPE_TAG = 'N',
    INFINITUM_TYPE_TAG = 'I',
    INT32_TYPE_TAG = 'i',
    FLOAT_TYPE_TAG = 'f',
    CHAR_TYPE_TAG = 'c',
    RGBA_COLOR_TYPE_TAG = 'r',
    MIDI_MESSAGE_TYPE_TAG = 'm',
    INT64_TYPE_TAG = 'h',
    TIME_TAG_TYPE_TAG = 't',
    DOUBLE_TYPE_TAG = 'd',
    STRING_TYPE_TAG = 's',
    SYMBOL_TYPE_TAG = 'S',
    BLOB_TYPE_TAG = 'b',
    ARRAY_BEGIN_TYPE_TAG = '[',
    ARRAY_END_TYPE_TAG = ']'
};

// Time tag representation
typedef uint64_t TimeTag;
static const TimeTag TimeTagImmediately = 1;

// Bundle element types
enum BundleElementType {
    BUNDLE_ELEMENT_MESSAGE,
    BUNDLE_ELEMENT_BUNDLE
};

// RGBA color type
struct RgbaColor {
    uint8_t r, g, b, a;
    RgbaColor() : r(0), g(0), b(0), a(0) {}
    RgbaColor(uint8_t r_, uint8_t g_, uint8_t b_, uint8_t a_) : r(r_), g(g_), b(b_), a(a_) {}
};

// MIDI message type
struct MidiMessage {
    uint8_t port, status, data1, data2;
    MidiMessage() : port(0), status(0), data1(0), data2(0) {}
    MidiMessage(uint8_t port_, uint8_t status_, uint8_t data1_, uint8_t data2_)
        : port(port_), status(status_), data1(data1_), data2(data2_) {}
};

// Blob type
struct Blob {
    const void* data;
    unsigned long size;
    Blob() : data(nullptr), size(0) {}
    Blob(const void* data_, unsigned long size_) : data(data_), size(size_) {}
};

// Symbol type (same as string but different semantic meaning)
struct Symbol {
    const char* value;
    Symbol() : value(nullptr) {}
    explicit Symbol(const char* value_) : value(value_) {}
};

} // namespace osc

#endif // INCLUDED_OSCPACK_OSCTYPES_H
