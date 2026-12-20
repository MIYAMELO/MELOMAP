// ─────────────────────────────────────────────────────────────────────────────
//  MELOMAP :: CV  — CV output expander for MELOMAP :: OSC
//
//  Sits to the RIGHT of MELOMAP. Reads MELOMAP's OSC-value snapshot and drives
//  8 CV output jacks from chosen OSC addresses (e.g. /mm/handx).
//  Chainable: [ MELOMAP ] → [ CV ] → [ CV ] → …
// ─────────────────────────────────────────────────────────────────────────────
#include "plugin.hpp"
#include "oscmap_expander.hpp"
#include <mutex>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

using namespace rack;

// ── MIYAMELO Lunar Crystal (matched to MELOMAP for a seamless look) ──────────
static inline NVGcolor CV_BG()      { return nvgRGB(  3,   3,  10); }
static inline NVGcolor CV_MOON()    { return nvgRGB(200, 224, 255); }
static inline NVGcolor CV_CRYSTAL() { return nvgRGB( 88, 216, 240); }
static inline NVGcolor CV_MIYA()    { return nvgRGB(  0, 229, 204); }

static void cvGlow(NVGcontext* vg, float x, float y, const char* s,
                   NVGcolor col, float ib, float ia, float ob, float oa) {
    NVGcolor g1=col; g1.a=oa; NVGcolor g2=col; g2.a=ia;
    nvgFontBlur(vg,ob); nvgFillColor(vg,g1); nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,ib); nvgFillColor(vg,g2); nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,0.f); nvgFillColor(vg,col); nvgText(vg,x,y,s,nullptr);
}
static void cvMoonText   (NVGcontext* vg,float x,float y,const char* s){ cvGlow(vg,x,y,s,CV_MOON(),   7.f,0.70f,22.f,0.42f); }
static void cvCrystalText(NVGcontext* vg,float x,float y,const char* s){ cvGlow(vg,x,y,s,CV_CRYSTAL(),7.f,0.67f,20.f,0.38f); }
static void cvMiyaText   (NVGcontext* vg,float x,float y,const char* s){ cvGlow(vg,x,y,s,CV_MIYA(),   7.f,0.67f,16.f,0.28f); }
static void cvCrystalDim (NVGcontext* vg,float x,float y,const char* s){
    NVGcolor col=CV_CRYSTAL(); col.a=0.45f; NVGcolor g=col; g.a=0.20f;
    nvgFontBlur(vg,5.f); nvgFillColor(vg,g);   nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,0.f); nvgFillColor(vg,col); nvgText(vg,x,y,s,nullptr);
}

// ── layout ────────────────────────────────────────────────────────────────
static constexpr int   CVN = 8;        // jacks per module
static constexpr float CVW = 60.f;     // 4 HP
static constexpr float CVH = 380.f;    // 3U
// jack centre Y: 最初のラベルは 48 (= title separator 37 + ~10, MIYAMELO標準)。
// pitch=38px で 8本目中心 333 → ハロー下端 347（MIX の RETURN/REC 下端と同じ安全値、
// VCV 下端の黄線を回避）。ラベルは端子中心の 19px 上。
static inline float JY(int j) { return 67.f + j * 38.f; }

// ── output ranges (OSC 0..1 → volts) ────────────────────────────────────────
enum { R_0_10 = 0, R_0_5, R_PM5, R_PM10, R_1VOCT, R_NUM };
static const char* RANGE_LABEL[R_NUM] = { "0..10V", "0..5V", "+/-5V", "+/-10V", "1V/oct" };
static float mapRange(int r, float x) {
    switch (r) {
        case R_0_10:  return x * 10.f;
        case R_0_5:   return x * 5.f;
        case R_PM5:   return (x - 0.5f) * 10.f;
        case R_PM10:  return (x - 0.5f) * 20.f;
        case R_1VOCT: return x * 10.f;   // 0..1 → 0..10V (10 octaves)
    }
    return x * 10.f;
}

static std::string cvShortName(const std::string& p) {
    if (p.empty()) return "";
    size_t s = p.find_last_of('/');
    std::string n = (s == std::string::npos) ? p : p.substr(s + 1);
    if (n.size() > 7) n = n.substr(0, 7);
    // Uppercase to match the MIX series all-caps labels (same 9px reads larger).
    for (char& c : n) c = (char)std::toupper((unsigned char)c);
    return n;
}

// ═════════════════════════════════════════════════════════════════════════════
//  Module
// ═════════════════════════════════════════════════════════════════════════════
struct OSCMapCVModule : Module, public OSCMapCVSource {
    enum ParamIds  { NUM_PARAMS };
    enum InputIds  { NUM_INPUTS };
    enum OutputIds { OUT_0, NUM_OUTPUTS = OUT_0 + CVN };
    enum LightIds  { NUM_LIGHTS };

    std::string jackPath[CVN];      // assigned OSC address per jack (write with setJackPath)
    std::mutex  pathMutex;          // guards jackPath between the UI and audio threads
    int         jackRange[CVN];     // output range per jack
    bool        jackSlew[CVN];      // smoothing on/off per jack
    float       slewState[CVN];     // smoothed value state
    int         cachedSlot[CVN];    // resolved snapshot slot index (-1 = none)
    float       slewCoeff = 0.f;
    dsp::ClockDivider resolveDivider;

    // UI thread. The audio thread compares these strings, so never write them unlocked.
    void setJackPath(int j, const std::string& path) {
        std::lock_guard<std::mutex> lock(pathMutex);
        jackPath[j] = path;
    }

    void initSlew(float sr) { slewCoeff = 1.f - std::exp(-1.f / (sr * 0.015f)); }  // 15ms

    OSCMapCVModule() {
        config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
        for (int j = 0; j < CVN; j++) {
            configOutput(OUT_0 + j, "CV " + std::to_string(j + 1));
            jackPath[j] = ""; jackRange[j] = R_0_10; jackSlew[j] = false;
            slewState[j] = 0.f; cachedSlot[j] = -1;
        }
        // KARENO hand-tracking defaults (works out of the box)
        jackPath[0] = "/mm/handx";
        jackPath[1] = "/mm/handy";
        jackPath[2] = "/mm/hand1";

        resolveDivider.setDivision(64);
        initSlew(44100.f);
    }

    void onSampleRateChange(const SampleRateChangeEvent& e) override { initSlew(e.sampleRate); }

    // Resolve the OSC snapshot from the left neighbour (MELOMAP or another CV
    // expander). A CV expander forwards its own left neighbour's source, so the
    // whole chain resolves back to the single MELOMAP source. Returns null if
    // there is no MELOMAP upstream.
    const OSCMapCVMessage* incoming() {
        auto* src = dynamic_cast<OSCMapCVSource*>(leftExpander.module);
        return src ? src->cvSource() : nullptr;
    }
    const OSCMapCVMessage* cvSource() override { return incoming(); }

    int findSlot(const OSCMapCVMessage* in, const std::string& path) {
        if (!in || path.empty()) return -1;
        int n = in->count; if (n > OSCMapCVMessage::MAX_SLOTS) n = OSCMapCVMessage::MAX_SLOTS;
        for (int i = 0; i < n; i++)
            if (in->slots[i].path[0] && path == in->slots[i].path) return i;
        return -1;
    }

    void process(const ProcessArgs&) override {
        const OSCMapCVMessage* in = incoming();
        bool ok = in && in->connected;

        // Re-resolve path→slot occasionally (paths rarely change).
        // try_lock: the audio thread never waits; it simply retries next time.
        if (resolveDivider.process()) {
            std::unique_lock<std::mutex> lock(pathMutex, std::try_to_lock);
            if (lock.owns_lock()) {
                for (int j = 0; j < CVN; j++)
                    cachedSlot[j] = ok ? findSlot(in, jackPath[j]) : -1;
            }
        }

        for (int j = 0; j < CVN; j++) {
            float x = 0.f;
            int s = cachedSlot[j];
            if (ok && s >= 0 && s < in->count)
                x = finiteUnit(in->slots[s].value);
            if (jackSlew[j]) slewState[j] += slewCoeff * (x - slewState[j]);
            else             slewState[j]  = x;
            if (!std::isfinite(slewState[j])) slewState[j] = 0.f;   // never hold or output NaN/Inf
            outputs[OUT_0 + j].setVoltage(mapRange(jackRange[j], slewState[j]));
        }
    }

    // OSC addresses currently available from the chain (UI thread; for the menu).
    std::vector<std::string> availablePaths() {
        std::vector<std::string> out;
        const OSCMapCVMessage* in = incoming();
        if (!in) return out;
        int n = in->count; if (n > OSCMapCVMessage::MAX_SLOTS) n = OSCMapCVMessage::MAX_SLOTS;
        for (int i = 0; i < n; i++)
            if (in->slots[i].path[0]) out.push_back(in->slots[i].path);
        return out;
    }

    json_t* dataToJson() override {
        json_t* root = json_object();
        json_t* jp = json_array(); json_t* jr = json_array(); json_t* js = json_array();
        for (int j = 0; j < CVN; j++) {
            json_array_append_new(jp, json_string(jackPath[j].c_str()));
            json_array_append_new(jr, json_integer(jackRange[j]));
            json_array_append_new(js, json_boolean(jackSlew[j]));
        }
        json_object_set_new(root, "jackPath",  jp);
        json_object_set_new(root, "jackRange", jr);
        json_object_set_new(root, "jackSlew",  js);
        return root;
    }

    void dataFromJson(json_t* root) override {
        if (json_t* jp = json_object_get(root, "jackPath"))
            for (int j = 0; j < CVN; j++) { json_t* v = json_array_get(jp, j); if (v && json_is_string(v)) setJackPath(j, json_string_value(v)); }
        if (json_t* jr = json_object_get(root, "jackRange"))
            for (int j = 0; j < CVN; j++) { json_t* v = json_array_get(jr, j); if (v && json_is_integer(v)) { int r = (int)json_integer_value(v); if (r >= 0 && r < R_NUM) jackRange[j] = r; } }
        if (json_t* js = json_object_get(root, "jackSlew"))
            for (int j = 0; j < CVN; j++) { json_t* v = json_array_get(js, j); if (v) jackSlew[j] = json_boolean_value(v); }
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  Assignment text field + custom output port with context menu
// ═════════════════════════════════════════════════════════════════════════════
struct CVPathField : ui::TextField {
    OSCMapCVModule* mod = nullptr;
    int jack = 0;
    void apply() { if (mod) mod->setJackPath(jack, text); }
    CVPathField() { box.size = Vec(180.f, 22.f); placeholder = "/mm/handx"; }
    void onChange(const ChangeEvent& e) override {
        ui::TextField::onChange(e);
        apply();
    }
    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS && (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER)) {
            apply();
            e.consume(this);
            return;
        }
        ui::TextField::onSelectKey(e);
        apply();
    }
};

struct CVOutPort : PJ301MPort {
    OSCMapCVModule* mod = nullptr;
    int jack = 0;

    void appendContextMenu(ui::Menu* menu) override {
        if (!mod) return;
        menu->addChild(new ui::MenuSeparator);
        menu->addChild(createMenuLabel("CV " + std::to_string(jack + 1) + "  \xe2\x80\x94  OSC address"));

        // Pick from OSC addresses currently present in the chain
        std::vector<std::string> paths = mod->availablePaths();
        if (paths.empty())
            menu->addChild(createMenuLabel("(no OSC entries \xe2\x80\x94 add them in MELOMAP)"));
        int jk = jack;
        OSCMapCVModule* m = mod;
        for (const std::string& p : paths) {
            std::string pp = p;
            menu->addChild(createCheckMenuItem(p, "",
                [m, jk, pp]() { return m->jackPath[jk] == pp; },
                [m, jk, pp]() { m->setJackPath(jk, pp); }));
        }

        // Manual entry
        auto* tf = new CVPathField;
        tf->text   = mod->jackPath[jack];
        tf->mod    = mod;
        tf->jack   = jack;
        menu->addChild(tf);
        menu->addChild(createMenuItem("Clear", "", [m, jk]() { m->setJackPath(jk, ""); }));

        // Output range
        menu->addChild(new ui::MenuSeparator);
        menu->addChild(createSubmenuItem("Range", RANGE_LABEL[mod->jackRange[jack]], [m, jk](ui::Menu* sub) {
            for (int r = 0; r < R_NUM; r++)
                sub->addChild(createCheckMenuItem(RANGE_LABEL[r], "",
                    [m, jk, r]() { return m->jackRange[jk] == r; },
                    [m, jk, r]() { m->jackRange[jk] = r; }));
        }));

        // Smoothing (camera jitter)
        menu->addChild(createCheckMenuItem("Smoothing (15ms)", "",
            [m, jk]() { return m->jackSlew[jk]; },
            [m, jk]() { m->jackSlew[jk] = !m->jackSlew[jk]; }));
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  Panel
// ═════════════════════════════════════════════════════════════════════════════
struct CVPanel : widget::Widget {
    OSCMapCVModule* module = nullptr;

    void draw(const DrawArgs& args) override {
        if (!std::isfinite(box.size.x) || box.size.x <= 0.f) return;
        NVGcontext* vg = args.vg;

        // Background
        nvgBeginPath(vg); nvgRect(vg, 0, 0, CVW, CVH);
        nvgFillColor(vg, CV_BG()); nvgFill(vg);

        // Radial glow
        NVGpaint grad = nvgRadialGradient(vg, CVW * 0.5f, CVH * 0.42f, 30.f, 200.f,
            nvgRGBA(0xc8, 0xe0, 0xff, 0x0a), nvgRGBA(0x03, 0x03, 0x0a, 0x00));
        nvgBeginPath(vg); nvgRect(vg, 0, 0, CVW, CVH);
        nvgFillPaint(vg, grad); nvgFill(vg);

        // Border
        NVGcolor moonDim = CV_MOON(); moonDim.a = 0.30f;
        nvgBeginPath(vg); nvgRect(vg, 2.5f, 2.5f, CVW - 5.f, CVH - 5.f);
        nvgStrokeColor(vg, moonDim); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);

        // Corner brackets
        const float bl = 9.6f, bi = 4.8f;
        NVGcolor bGlow = CV_MOON(); bGlow.a = 0.35f;
        NVGcolor bSolid = CV_MOON(); bSolid.a = 0.90f;
        nvgLineCap(vg, NVG_BUTT);
        auto bracket = [&](float x0,float y0,float x1,float y1,float x2,float y2){
            nvgBeginPath(vg); nvgMoveTo(vg,x0,y0); nvgLineTo(vg,x1,y1); nvgLineTo(vg,x2,y2);
            nvgStrokeColor(vg,bGlow);  nvgStrokeWidth(vg,4.8f); nvgStroke(vg);
            nvgBeginPath(vg); nvgMoveTo(vg,x0,y0); nvgLineTo(vg,x1,y1); nvgLineTo(vg,x2,y2);
            nvgStrokeColor(vg,bSolid); nvgStrokeWidth(vg,1.2f); nvgStroke(vg);
        };
        bracket(bi,bi+bl,        bi,bi,        bi+bl,bi);
        bracket(CVW-bi-bl,bi,     CVW-bi,bi,     CVW-bi,bi+bl);
        bracket(bi,CVH-bi-bl,     bi,CVH-bi,     bi+bl,CVH-bi);
        bracket(CVW-bi-bl,CVH-bi, CVW-bi,CVH-bi, CVW-bi,CVH-bi-bl);

        // Title separator (MIYAMELO標準: y=37, x=10..W-10)
        NVGcolor hs = CV_MOON(); hs.a = 0.20f;
        nvgStrokeColor(vg, hs); nvgStrokeWidth(vg, 0.5f);
        nvgBeginPath(vg); nvgMoveTo(vg, 10.f, 37.f); nvgLineTo(vg, CVW - 10.f, 37.f); nvgStroke(vg);

        // Port halos (2-layer moon ring)
        for (int j = 0; j < CVN; j++) {
            float px = CVW * 0.5f, py = JY(j);
            NVGcolor ho = CV_MOON(); ho.a = 0.18f;
            nvgStrokeWidth(vg, 6.f); nvgStrokeColor(vg, ho);
            nvgBeginPath(vg); nvgCircle(vg, px, py, 11.f); nvgStroke(vg);
            NVGcolor hi = CV_MOON(); hi.a = 0.38f;
            nvgStrokeWidth(vg, 1.2f); nvgStrokeColor(vg, hi);
            nvgBeginPath(vg); nvgCircle(vg, px, py, 12.f); nvgStroke(vg);
        }
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer != 1) return;
        if (!std::isfinite(box.size.x) || box.size.x <= 0.f) return;
        NVGcontext* vg = args.vg;
        auto font = APP->window->loadFont(rack::asset::system("res/fonts/ShareTechMono-Regular.ttf"));
        if (!font) return;
        nvgFontFaceId(vg, font->handle);

        // Header — MIYAMELO標準: タイトル(moon,16px,y=18) + MIYAMELOブランド(jade,y=30)。
        // 幅が狭い(4HP)ためブランドはタイトルの下に中央寄せで積む。
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 16.f); cvMoonText(vg, CVW * 0.5f, 18.f, "CV");
        nvgFontSize(vg, 9.f);  cvMiyaText(vg, CVW * 0.5f, 30.f, "MELOMAP");

        // Left-edge EXP connection indicator
        bool linked = module && module->leftExpander.module &&
            (module->leftExpander.module->model == modelOSCMap ||
             module->leftExpander.module->model == modelOSCMapCV);
        {
            float ex = 3.f, ey = 50.f, bh = 22.f;
            NVGcolor eg = CV_MOON(); eg.a = linked ? 0.72f : 0.18f;
            nvgStrokeWidth(vg, 5.f); nvgStrokeColor(vg, eg);
            nvgBeginPath(vg); nvgMoveTo(vg, ex, ey - bh * 0.5f); nvgLineTo(vg, ex, ey + bh * 0.5f); nvgStroke(vg);
            NVGcolor es = CV_MOON(); es.a = linked ? 0.95f : 0.40f;
            nvgStrokeWidth(vg, 1.5f); nvgStrokeColor(vg, es);
            nvgBeginPath(vg); nvgMoveTo(vg, ex, ey - bh * 0.5f); nvgLineTo(vg, ex, ey + bh * 0.5f); nvgStroke(vg);
        }

        // Per-jack labels — crystal 9px (MIYAMELO列ヘッダーと同寸/同発光)、
        // 端子中心の19px上（前後の端子ハローに被らないよう間隔中央に配置）。
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFontSize(vg, 9.f);
        for (int j = 0; j < CVN; j++) {
            std::string p = module ? module->jackPath[j] : "";
            float ly = JY(j) - 19.f;
            if (!p.empty()) cvCrystalText(vg, CVW * 0.5f, ly, cvShortName(p).c_str());
            else            cvCrystalDim (vg, CVW * 0.5f, ly, std::to_string(j + 1).c_str());
        }
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  ModuleWidget
// ═════════════════════════════════════════════════════════════════════════════
struct OSCMapCVWidget : ModuleWidget {
    OSCMapCVWidget(OSCMapCVModule* module) {
        setModule(module);
        box.size = Vec(CVW, CVH);

        auto* panel = new CVPanel;
        panel->module = module;
        panel->box.size = box.size;
        addChild(panel);

        for (int j = 0; j < CVN; j++) {
            auto* p = createOutputCentered<CVOutPort>(
                Vec(CVW * 0.5f, JY(j)), module, OSCMapCVModule::OUT_0 + j);
            p->mod = module; p->jack = j;
            addOutput(p);
        }
    }

    void step() override {
        ModuleWidget::step();
        auto* m = dynamic_cast<OSCMapCVModule*>(module);
        if (!m) return;
        // Reflect assignment / range / smoothing in the jack hover tooltip.
        for (int j = 0; j < CVN; j++) {
            std::string nm = "CV " + std::to_string(j + 1);
            if (!m->jackPath[j].empty())
                nm += "  [ " + m->jackPath[j] + " ]  " + RANGE_LABEL[m->jackRange[j]];
            else
                nm += "  (unassigned)";
            if (m->jackSlew[j]) nm += "  ~smoothed";
            m->outputInfos[OSCMapCVModule::OUT_0 + j]->name = nm;
        }
    }
};

Model* modelOSCMapCV = createModel<OSCMapCVModule, OSCMapCVWidget>("OSCMapCV");
