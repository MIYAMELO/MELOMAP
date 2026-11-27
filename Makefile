# If RACK_DIR is not defined when calling the Makefile, default to two directories above
RACK_DIR ?= ../..


include $(RACK_DIR)/arch.mk

# OSCpack sources - platform specific
ifdef ARCH_WIN
    SOURCES += $(wildcard src/osc/oscpack/ip/win32/*.cpp)
    LDFLAGS += -lws2_32 -lwinmm
else
    SOURCES += $(wildcard src/osc/oscpack/ip/posix/*.cpp)
endif

# Common OSCpack sources
SOURCES += $(wildcard src/osc/oscpack/ip/*.cpp)
SOURCES += $(wildcard src/osc/oscpack/osc/*.cpp)

# Plugin sources
SOURCES += $(wildcard src/*.cpp)

# Include path for oscpack headers
FLAGS += -Isrc/osc

# Distribution files
DISTRIBUTABLES += $(wildcard LICENSE*) res

include $(RACK_DIR)/plugin.mk
