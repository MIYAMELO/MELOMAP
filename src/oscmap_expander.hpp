#pragma once
#include <rack.hpp>
#include <cmath>

// ─────────────────────────────────────────────────────────────────────────────
//  MELOMAP → MELOMAP CV expander
//
//  MELOMAP keeps a fixed-size snapshot of its OSC entries (path + current
//  normalized value). Each MELOMAP CV expander to its right reads it through
//  OSCMapCVSource (below) and drives its CV jacks. Expanders can be chained:
//
//     [ MELOMAP ] → [ CV ] → [ CV ] → ...
// ─────────────────────────────────────────────────────────────────────────────

// Clamp to 0..1, and turn NaN/Inf into 0 (rack::clamp() turns NaN into the maximum).
inline float finiteUnit(float x) {
    return std::isfinite(x) ? rack::math::clamp(x, 0.f, 1.f) : 0.f;
}

struct OSCMapCVMessage {
    static constexpr int MAX_SLOTS = 64;   // max OSC entries mirrored to the chain
    static constexpr int PATH_LEN  = 48;   // max OSC address length (truncated)

    bool connected = false;
    int  count     = 0;                    // number of valid slots

    struct Slot {
        char  path[PATH_LEN] = {};         // OSC address, e.g. "/mm/handx"
        float value = 0.f;                 // latest normalized value 0..1
    } slots[MAX_SLOTS];
};

// ─────────────────────────────────────────────────────────────────────────────
//  Direct-access interface (same-plugin, like the MIYAMELO MIXER → EXP4 pattern).
//
//  Both MELOMAP and each MELOMAP CV expander implement this. A CV expander reads
//  its left neighbour's snapshot directly (no VCV message-flip needed — MELOMAP's
//  process() is empty / UI-thread driven, so the flip mechanism is unreliable
//  here). Chaining: a CV expander's cvSource() forwards its own left neighbour's
//  snapshot, so the whole chain resolves back to the single MELOMAP source.
//
//  Values are floats updated on the UI thread and read on the audio thread — a
//  benign race, exactly as the MIXER reads its EXP4 members.
// ─────────────────────────────────────────────────────────────────────────────
struct OSCMapCVSource {
    virtual ~OSCMapCVSource() {}
    virtual const OSCMapCVMessage* cvSource() = 0;
};
