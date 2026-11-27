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

#ifndef INCLUDED_OSCPACK_OSCEXCEPTION_H
#define INCLUDED_OSCPACK_OSCEXCEPTION_H

#include <exception>
#include <cstring>

namespace osc {

class Exception : public std::exception {
    char what_[256];
public:
    Exception() noexcept { what_[0] = '\0'; }
    Exception(const char* what) noexcept {
        std::strncpy(what_, what, 255);
        what_[255] = '\0';
    }
    Exception(const Exception& e) noexcept {
        std::strncpy(what_, e.what_, 255);
        what_[255] = '\0';
    }
    Exception& operator=(const Exception& e) noexcept {
        std::strncpy(what_, e.what_, 255);
        what_[255] = '\0';
        return *this;
    }
    virtual ~Exception() noexcept {}
    virtual const char* what() const noexcept override { return what_; }
};

class MalformedPacketException : public Exception {
public:
    MalformedPacketException(const char* what = "malformed packet") : Exception(what) {}
};

class MalformedBundleException : public Exception {
public:
    MalformedBundleException(const char* what = "malformed bundle") : Exception(what) {}
};

class MalformedMessageException : public Exception {
public:
    MalformedMessageException(const char* what = "malformed message") : Exception(what) {}
};

class WrongArgumentTypeException : public Exception {
public:
    WrongArgumentTypeException(const char* what = "wrong argument type") : Exception(what) {}
};

class MissingArgumentException : public Exception {
public:
    MissingArgumentException(const char* what = "missing argument") : Exception(what) {}
};

class ExcessArgumentException : public Exception {
public:
    ExcessArgumentException(const char* what = "excess argument") : Exception(what) {}
};

class OutOfBufferMemoryException : public Exception {
public:
    OutOfBufferMemoryException(const char* what = "out of buffer memory") : Exception(what) {}
};

} // namespace osc

#endif // INCLUDED_OSCPACK_OSCEXCEPTION_H
