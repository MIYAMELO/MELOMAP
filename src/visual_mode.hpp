// =============================================================================
//  visual_mode.hpp — MIYAMELO「ビジュアル面」の土台（全モジュール共通）
// =============================================================================
//
//  キー V（文字入力中は無視）またはパネルの空いている所をダブルクリックで、
//  MIYAMELO の全モジュールが一斉にフェードしてビジュアル面に切り替わる。
//  もう一度押すと元の盤面に戻る。
//
//  各モジュールは「主役（HERO＝音が変わる）」か「ユーティリティ（UTILITY）」を持つ。
//  描画の中身は各モジュールが後から drawFn に足す（今は空＝枠の細線だけ）。
//  描画は drawLayer の layer 1（Room brightness を下げても光る）。
//
//  使い方（ModuleWidget のコンストラクタの最後で）:
//      #include "visual_mode.hpp"          // Makefile に FLAGS += -I../common
//      miyamelo::visual::attach(this, miyamelo::visual::HERO);
//  描画を足す時:
//      auto* vis = miyamelo::visual::attach(this, miyamelo::visual::HERO);
//      vis->drawFn = [=](const miyamelo::visual::Ctx& c) { ... c.vg に描く ... };
//
//  ── 全プラグインで状態を共有する仕組み ──
//  プラグインは別々の dylib なので static 変数は共有されない。
//  そこで状態はプロセス共通の環境変数 MIYAMELO_VISUAL に
//  「on fromFade t0」を書く（UI スレッドだけが読み書きする）。
//  時刻は libRack の system::getTime() なので全モジュールのフェードが揃う。
//  キー受付は Scene に 1 個だけ置く（MIYAMELO_VISUAL_KEY で重複防止）。
// =============================================================================
#pragma once
#include <rack.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <cstdlib>
#include <functional>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>
#include <algorithm>
#include <map>
#ifdef __APPLE__
#include <dlfcn.h>
#endif

namespace miyamelo {
namespace visual {

enum Role { HERO, UTILITY };

static constexpr float FADE_SEC = 0.8f;
static constexpr const char* ENV_STATE = "MIYAMELO_VISUAL";
static constexpr const char* ENV_KEY   = "MIYAMELO_VISUAL_KEY";

// 基本色＝今の一色（月銀 #c8e0ff）。明るさ（alpha）で音の動きを表す。
inline NVGcolor baseColor(float a = 1.f) {
    NVGcolor c = nvgRGB(200, 224, 255);
    c.a = a;
    return c;
}
inline NVGcolor bgColor(float a = 1.f) {
    NVGcolor c = nvgRGB(3, 3, 10);
    c.a = a;
    return c;
}

// ---- 共有状態 ---------------------------------------------------------------
// 層（LICHTSCHIFF の ①〜④。名前は未定なので番号）：1＝一つの星（パネルの上）／2＝星図（画面全体）。
// 文字列の後ろに足すだけなので、古いプラグイン（前の3つだけ読む）が読んでも壊れない。
// 古いプラグインが V で書き直すと後ろが消え、層は 1 に戻る。
struct State {
    int on = 0;
    float from = 0.f;   // 切り替えた瞬間のフェード値（途中で押し直しても跳ばない）
    double t0 = -1e9;
    int mode = 1;
    float skyFrom = 0.f;  // 星図のフェードの、切り替えた瞬間の値
    double mt0 = -1e9;
};

inline State readState() {
    State s;
    const char* v = std::getenv(ENV_STATE);
    if (v) {
        int n = std::sscanf(v, "%d %f %lf %d %f %lf", &s.on, &s.from, &s.t0, &s.mode, &s.skyFrom, &s.mt0);
        if (n < 4 || s.mode < 1 || s.mode > 2) { s.mode = 1; s.skyFrom = 0.f; s.mt0 = -1e9; }
    }
    return s;
}
inline void writeState(const State& s) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%d %.4f %.6f %d %.4f %.6f", s.on, s.from, s.t0, s.mode, s.skyFrom, s.mt0);
    setenv(ENV_STATE, buf, 1);
}
inline float smooth01(double t0, float from, float target) {
    float p = (float)((rack::system::getTime() - t0) / FADE_SEC);
    if (!(p < 1.f)) return target;
    if (p < 0.f) p = 0.f;
    p = p * p * (3.f - 2.f * p);
    return from + (target - from) * p;
}
// 0 = 星図なし / 1 = 星図が全面
inline float skyFade() {
    State s = readState();
    return smooth01(s.mt0, s.skyFrom, (s.on && s.mode == 2) ? 1.f : 0.f);
}

// 0 = 元の盤面 / 1 = ビジュアル面
inline float fade() {
    State s = readState();
    float target = s.on ? 1.f : 0.f;
    float p = (float)((rack::system::getTime() - s.t0) / FADE_SEC);
    if (!(p < 1.f)) return target;   // NaN も完了扱い
    if (p < 0.f) p = 0.f;
    p = p * p * (3.f - 2.f * p);     // smoothstep
    return s.from + (target - s.from) * p;
}

inline bool isOn() { return readState().on != 0; }

// V：元の盤面 ⇄ ①（どの層にいても、オフにする時は全部消える）
inline void toggle() {
    State s = readState();
    double now = rack::system::getTime();
    s.skyFrom = skyFade(); s.mt0 = now;
    s.from = fade(); s.t0 = now;
    s.on = s.on ? 0 : 1;
    s.mode = 1;
    writeState(s);
}
// Shift+V：層を送る（今は ①→②→①。オフの時は ② から始める）
inline void nextMode() {
    State s = readState();
    double now = rack::system::getTime();
    s.skyFrom = skyFade(); s.mt0 = now;
    if (!s.on) { s.from = fade(); s.t0 = now; s.on = 1; s.mode = 2; }
    else s.mode = (s.mode == 2) ? 1 : 2;
    writeState(s);
}

// ---- 描画コンテキスト ---------------------------------------------------------
struct Ctx {
    NVGcontext* vg;
    rack::math::Vec size;      // パネルの幅・高さ
    float fade;                // 0〜1（フェード中の値）
    Role role;
    float level;               // 役割ごとの明るさ上限（主役 1.0 / ユーティリティ 0.25）
    rack::engine::Module* module;
    NVGcolor color(float a) const { return baseColor(a * level * fade); }
};

// ---- 最終出力の波形（全プラグインで共有） ------------------------------------------
// プラグインは別々の dylib なので、プロセスに1つだけの置き場を作り、その住所を環境変数に置く。
// 置き場は一度作ったら消さない（モジュールを消しても読む側が迷子にならないように）。
// 書くのは最終出力を出すモジュール（今は MIXER 16 の OUT L/R）、読むのはどのモジュールでもよい。
struct OutputTap {
    static constexpr int N = 4096;      // 2 の累乗
    static constexpr unsigned MAGIC = 0x4D594F54u;
    unsigned magic = MAGIC;
    float L[N] = {}, R[N] = {};
    std::atomic<int> pos{0};
    void push(float l, float r) {       // 音声スレッドから
        int p = pos.load(std::memory_order_relaxed);
        L[p] = l; R[p] = r;
        pos.store((p + 1) & (N - 1), std::memory_order_release);
    }
};

inline OutputTap* outputTap() {         // UI スレッド（モジュール・ウィジェットの生成時）で呼ぶ
    static constexpr const char* ENV = "MIYAMELO_OUTPUT_TAP";
    if (const char* v = std::getenv(ENV)) {
        auto* t = reinterpret_cast<OutputTap*>(std::strtoull(v, nullptr, 16));
        if (t && t->magic == OutputTap::MAGIC) return t;
    }
    auto* t = new OutputTap;            // 意図して解放しない
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long)(uintptr_t)t);
    setenv(ENV, buf, 1);
    return t;
}

// ---- モジュールごとの出口の波形（全プラグインで共有） ----------------------------------
// 書く側（例：WADATSUMI）は自分のモジュール id で枠を1つ借り、出口の値を毎サンプル入れる。
// 読む側（例：KAMUY）はケーブルをたどって見つけたモジュールの id で枠を探して読む。
// 置き場はプロセスに1つ・消さない（OutputTap と同じ考え方）。借りる・返すは原子操作だけ＝音声スレッドで安全。
struct TapSlot {
    static constexpr int N = 4096;      // 2 の累乗
    std::atomic<int64_t> owner{0};      // 0 = 空き / それ以外 = モジュール id
    std::atomic<int> pos{0};
    float buf[N] = {};
    void push(float v) {
        int p = pos.load(std::memory_order_relaxed);
        buf[p] = v;
        pos.store((p + 1) & (N - 1), std::memory_order_release);
    }
};

struct TapRegistry {
    static constexpr int SLOTS = 64;
    static constexpr unsigned MAGIC = 0x4D595441u;
    unsigned magic = MAGIC;
    TapSlot slots[SLOTS];

    TapSlot* find(int64_t id) {
        if (id <= 0) return nullptr;
        for (TapSlot& t : slots)
            if (t.owner.load(std::memory_order_acquire) == id) return &t;
        return nullptr;
    }
    TapSlot* claim(int64_t id) {        // 音声スレッドから呼んでよい（確保しない）
        if (TapSlot* t = find(id)) return t;
        for (TapSlot& t : slots) {
            int64_t expected = 0;
            if (t.owner.compare_exchange_strong(expected, id)) return &t;
        }
        return nullptr;
    }
};

inline TapRegistry* tapRegistry() {    // UI スレッド（モジュールの生成時など）で呼ぶ
    static constexpr const char* ENV = "MIYAMELO_TAP_REGISTRY";
    if (const char* v = std::getenv(ENV)) {
        auto* r = reinterpret_cast<TapRegistry*>(std::strtoull(v, nullptr, 16));
        if (r && r->magic == TapRegistry::MAGIC) return r;
    }
    auto* r = new TapRegistry;          // 意図して解放しない
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long)(uintptr_t)r);
    setenv(ENV, buf, 1);
    return r;
}

// from の出力 outId からケーブルを下流へたどり、モデル slug が target のモジュールを探す（UI スレッド）。
// 途中のモジュールは「入った番号と同じ番号の出力」から先へ進む（SOURCE の CH 単位の通り道に合う）。
inline int64_t findDownstream(rack::engine::Module* from, int outId, const char* target, int maxDepth = 4) {
    if (!from || !APP || !APP->engine) return 0;
    std::vector<rack::engine::Cable*> cables;
    for (int64_t cid : APP->engine->getCableIds())
        if (rack::engine::Cable* c = APP->engine->getCable(cid)) cables.push_back(c);
    std::vector<std::pair<rack::engine::Module*, int>> frontier{{from, outId}};
    for (int depth = 0; depth < maxDepth && !frontier.empty(); depth++) {
        std::vector<std::pair<rack::engine::Module*, int>> next;
        for (auto& fo : frontier)
            for (rack::engine::Cable* c : cables) {
                if (c->outputModule != fo.first || c->outputId != fo.second || !c->inputModule) continue;
                rack::engine::Module* in = c->inputModule;
                if (in->model && in->model->slug == target) return in->id;
                if (c->inputId < (int)in->outputs.size()) next.push_back({in, c->inputId});
            }
        frontier.swap(next);
    }
    return 0;
}

// ---- 波形を光の線で描く道具（KAMUY・MIXER 16 などで共通） -----------------------
// モジュール側は「直近の出力をためる輪」を持つだけ（音声スレッドが書く・ここは読むだけ）:
//     static constexpr int VIZ_N = 2048;   // 2 の累乗
//     float viz[VIZ_N] = {};  std::atomic<int> vizPos{0};
//     process() で: int p = vizPos.load(relaxed); viz[p] = v; vizPos.store((p+1)&(VIZ_N-1), release);
// 描く側は Scope を drawFn に持たせて draw() を呼ぶ。
struct Scope {
    static constexpr int PTS = 160;     // 1本の線の点数
    static constexpr int TRAIL = 6;     // 残像の本数（今の線を含む）
    static constexpr int MAXCH = 2;
    std::shared_ptr<std::vector<float>> trail =
        std::make_shared<std::vector<float>>(PTS * TRAIL * MAXCH, 0.f);
    std::shared_ptr<int> head = std::make_shared<int>(0);
    std::shared_ptr<float> level = std::make_shared<float>(0.f);
    bool vertical = true;      // true: 時間＝上→下 / false: 時間＝左→右
    bool fullBright = false;   // true: 役割による減光をしない（フェードだけ効く）
    float ampScale = 1.f;      // 振れの大きさ（±1 の値が area の半分×0.72 になるのが 1）

    // bufs[ch][N] / pos = 次に書く位置。area = 描く範囲。
    void draw(const Ctx& c, const float* const* bufs, int nch, int N, int pos,
              rack::math::Rect area) const {
        nch = std::min(std::max(nch, 1), MAXCH);
        auto at = [&](int ch, int i) { return bufs[ch][(pos + i + 2 * N) & (N - 1)]; };
        auto mono = [&](int i) { float v = 0.f; for (int ch = 0; ch < nch; ch++) v += at(ch, i); return v; };

        // 直近の上り0交差 2つから周期を出し、2周期ぶんを位相を揃えて切り出す（形が止まって見える）
        int c1 = -1, c0 = -1;
        for (int i = -2; i > -N + 2 && c0 < 0; i--) {
            if (mono(i - 1) < 0.f && mono(i) >= 0.f) { if (c1 < 0) c1 = i; else if (c1 - i >= 8) c0 = i; }
        }
        int span, end;
        if (c1 < 0)      { span = 512; end = -1; }
        else if (c0 < 0) { span = 512; end = c1; }
        else             { span = rack::clamp(2 * (c1 - c0), 16, N / 2); end = c1; }

        float peak = 0.f;
        for (int ch = 0; ch < nch; ch++)
            for (int i = 0; i < span; i++) peak = std::max(peak, std::fabs(at(ch, end - i)));
        *level += (peak - *level) * 0.15f;

        std::vector<float>& tr = *trail;
        int h = *head;
        for (int ch = 0; ch < nch; ch++)
            for (int k = 0; k < PTS; k++) {
                int i = end - span + (int)((float)k / (PTS - 1) * span);
                tr[(ch * TRAIL + h) * PTS + k] = at(ch, i);
            }
        *head = (h + 1) % TRAIL;

        NVGcontext* vg = c.vg;
        auto col = [&](float a) { return fullBright ? baseColor(a * c.fade) : c.color(a); };
        const float x0 = area.pos.x, y0 = area.pos.y, w = area.size.x, hh = area.size.y;
        const float cx = x0 + w * 0.5f, cy = y0 + hh * 0.5f;
        const float amp = (vertical ? w : hh) * 0.36f * ampScale;
        float lv = rack::clamp(*level * 1.4f, 0.f, 1.f);

        // 奥のやわらかい光（音が大きいほど広がる）
        float r = std::min(w, hh);
        NVGpaint glow = nvgRadialGradient(vg, cx, cy, r * 0.05f, r * (0.3f + 0.6f * lv),
                                          col(0.10f * lv), col(0.f));
        nvgBeginPath(vg); nvgRect(vg, x0, y0, w, hh); nvgFillPaint(vg, glow); nvgFill(vg);

        // 中心の細い軸（無音でもここに戻る）
        nvgBeginPath(vg);
        if (vertical) { nvgMoveTo(vg, cx, y0); nvgLineTo(vg, cx, y0 + hh); }
        else          { nvgMoveTo(vg, x0, cy); nvgLineTo(vg, x0 + w, cy); }
        nvgStrokeColor(vg, col(0.10f)); nvgStrokeWidth(vg, 0.6f); nvgStroke(vg);

        nvgLineCap(vg, NVG_ROUND); nvgLineJoin(vg, NVG_ROUND);
        auto line = [&](int ch, int slot) {
            nvgBeginPath(vg);
            for (int k = 0; k < PTS; k++) {
                float t = (float)k / (PTS - 1);
                float v = rack::clamp(tr[(ch * TRAIL + slot) * PTS + k], -1.2f, 1.2f) * amp;
                float x = vertical ? cx + v : x0 + w * t;
                float y = vertical ? y0 + hh * t : cy - v;
                if (k == 0) nvgMoveTo(vg, x, y); else nvgLineTo(vg, x, y);
            }
        };
        for (int ch = 0; ch < nch; ch++) {
            float chb = (ch == 0) ? 1.f : 0.6f;     // 2本目（R）は少し控えめ
            for (int a = TRAIL - 1; a >= 1; a--) {   // 残像（古いほど薄い）
                float fa = 1.f - (float)a / TRAIL;
                line(ch, (h - a + TRAIL) % TRAIL);
                nvgStrokeColor(vg, col(0.12f * fa * (0.3f + lv) * chb)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
            }
            float b = (0.35f + 0.65f * lv) * chb;    // 今の線：にじみ2層＋芯
            line(ch, h);
            nvgStrokeColor(vg, col(0.10f * b)); nvgStrokeWidth(vg, 9.f);  nvgStroke(vg);
            nvgStrokeColor(vg, col(0.28f * b)); nvgStrokeWidth(vg, 3.5f); nvgStroke(vg);
            nvgStrokeColor(vg, col(0.95f * b)); nvgStrokeWidth(vg, 1.2f); nvgStroke(vg);
        }
    }
};

// ---- キー受付（Scene に 1 個だけ） ----------------------------------------------
// VCV が前面に来たら入力ソースを英字（ABC）へ。日本語入力のままだと
// キー操作のたびに変換の印が出る。Makefile を触らずに済むよう Carbon は dlopen で読む。
inline void selectAsciiInput() {
#ifdef __APPLE__
    typedef const void* (*CopyFn)();
    typedef int (*SelectFn)(const void*);
    typedef void (*ReleaseFn)(const void*);
    static CopyFn copyFn = nullptr;
    static SelectFn selectFn = nullptr;
    static ReleaseFn releaseFn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        void* h = dlopen("/System/Library/Frameworks/Carbon.framework/Carbon", RTLD_LAZY);
        if (h) {
            copyFn = (CopyFn)dlsym(h, "TISCopyCurrentASCIICapableKeyboardLayoutInputSource");
            selectFn = (SelectFn)dlsym(h, "TISSelectInputSource");
            releaseFn = (ReleaseFn)dlsym(h, "CFRelease");
        }
    }
    if (!copyFn || !selectFn) return;
    const void* src = copyFn();
    if (!src) return;
    selectFn(src);
    if (releaseFn) releaseFn(src);
#endif
}

struct KeyCatcher : rack::widget::Widget {
    bool wasFocused = false;

    void step() override {
        if (parent) box = rack::math::Rect(rack::math::Vec(0, 0), parent->box.size);
        // 起動時と、他のアプリから VCV に戻るたびに英字へ
        if (APP && APP->window && APP->window->win) {
            bool focused = glfwGetWindowAttrib(APP->window->win, GLFW_FOCUSED) != 0;
            if (focused && !wasFocused) selectAsciiInput();
            wasFocused = focused;
        }
        Widget::step();
    }
    // MIYAMELO のパネルの空き（ノブ・端子の上ではない所）をダブルクリックで切り替え。
    // クリックは消費しない＝下のモジュール・端子・ケーブルの操作はそのまま動く。
    double lastPress = -1e9;
    rack::math::Vec lastPos;
    void onButton(const ButtonEvent& e) override {
        if (e.button != GLFW_MOUSE_BUTTON_LEFT || e.action != GLFW_PRESS) return;
        if (!onMiyameloPanel()) { lastPress = -1e9; return; }
        double now = rack::system::getTime();
        if (now - lastPress < 0.35 && e.pos.minus(lastPos).norm() < 6.f) {
            toggle();
            lastPress = -1e9;
        } else {
            lastPress = now;
            lastPos = e.pos;
        }
    }
    static bool onMiyameloPanel() {
        rack::widget::Widget* w = APP->event->getHoveredWidget();
        if (!w) return false;
        if (dynamic_cast<rack::app::ParamWidget*>(w) || dynamic_cast<rack::app::PortWidget*>(w)) return false;
        for (; w; w = w->parent) {
            if (auto* mw = dynamic_cast<rack::app::ModuleWidget*>(w))
                return mw->module && mw->model && mw->model->plugin
                       && mw->model->plugin->brand == "MIYAMELO";
            if (dynamic_cast<rack::app::ParamWidget*>(w) || dynamic_cast<rack::app::PortWidget*>(w)) return false;
        }
        return false;
    }

    void onHoverKey(const HoverKeyEvent& e) override {
        if (e.key == GLFW_KEY_V && e.action == GLFW_PRESS
            && (e.mods & RACK_MOD_MASK) == 0) {
            // 文字入力中（ポートメモ・検索欄など）は横取りしない
            rack::widget::Widget* sel = APP->event->getSelectedWidget();
            if (sel && dynamic_cast<rack::ui::TextField*>(sel)) return;
            toggle();
            e.consume(this);
        }
    }
};

inline void installKeyCatcher() {
    if (std::getenv(ENV_KEY)) return;
    if (!APP || !APP->scene) return;
    APP->scene->addChild(new KeyCatcher);
    setenv(ENV_KEY, "1", 1);
}

// ---- 名簿（② 以降で、各モジュールの drawFn を画面全体の地図の上で描くため） --------------
// プラグインは別々の dylib なので、名簿もプロセスに1つ（住所を環境変数に置く）。
// 載せるのは型に依らない最小限（ModuleWidget・drawFn の住所・役割・版）。版が違う物は描かない。
static constexpr int REG_VER = 1;
struct RegEntry {
    rack::app::ModuleWidget* mw;
    std::function<void(const Ctx&)>* fn;
    Role role;
    int ver;
};
struct Registry {
    static constexpr unsigned MAGIC = 0x4D59524Eu;
    unsigned magic = MAGIC;
    std::vector<RegEntry> e;
};
inline Registry* registry() {    // UI スレッドだけが使う
    static constexpr const char* ENV = "MIYAMELO_VISUAL_REG";
    if (const char* v = std::getenv(ENV)) {
        auto* r = reinterpret_cast<Registry*>(std::strtoull(v, nullptr, 16));
        if (r && r->magic == Registry::MAGIC) return r;
    }
    auto* r = new Registry;     // 意図して解放しない
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long)(uintptr_t)r);
    setenv(ENV, buf, 1);
    return r;
}

// ---- ② 星図：ラックの並びを地図にして、画面にちょうど収める --------------------------------
// Scene に1枚だけ（MIYAMELO_VISUAL_SKY で重複防止）。② の間だけ大きさを持ち、イベントは一切受けない。
// 行（ラックの段）ごとに左→右の順を保ち、モジュール同士のすき間を詰めてから、全体を画面に合わせて縮める。
// 大きさはパネルの実際の幅のまま（大事さで大小をつけない）。drawFn が無いモジュールは小さな点。
struct Sky : rack::widget::Widget {
    void step() override {
        float f = skyFade();
        bool on = f > 0.001f && APP && APP->scene && APP->scene->rackScroll;
        box = on ? APP->scene->rackScroll->box : rack::math::Rect(rack::math::Vec(0, 0), rack::math::Vec(0, 0));
        Widget::step();
    }
    void onHover(const HoverEvent&) override {}
    void onButton(const ButtonEvent&) override {}
    void onHoverKey(const HoverKeyEvent&) override {}
    void onHoverText(const HoverTextEvent&) override {}
    void onHoverScroll(const HoverScrollEvent&) override {}
    void onDragHover(const DragHoverEvent&) override {}
    void onPathDrop(const PathDropEvent&) override {}

    void draw(const DrawArgs& args) override {
        float f = skyFade();
        if (f <= 0.001f || box.size.x <= 0.f || box.size.y <= 0.f) return;
        if (APP->scene->browser && APP->scene->browser->isVisible()) return;   // モジュールブラウザは隠さない
        NVGcontext* vg = args.vg;
        const float W = box.size.x, H = box.size.y;
        nvgBeginPath(vg); nvgRect(vg, 0, 0, W, H); nvgFillColor(vg, bgColor(f)); nvgFill(vg);

        // 名簿を引けるように
        Registry* reg = registry();
        auto findFn = [&](rack::app::ModuleWidget* mw) -> const RegEntry* {
            for (auto& r : reg->e) if (r.mw == mw && r.ver == REG_VER) return &r;
            return nullptr;
        };

        // 行ごとに集めて、左→右に並べ、すき間を詰める
        struct Item { rack::app::ModuleWidget* mw; rack::math::Rect r; };
        std::map<int, std::vector<Item>> rows;
        for (rack::app::ModuleWidget* mw : APP->scene->rack->getModules()) {
            if (!mw || !mw->module) continue;
            int row = (int)std::lround(mw->box.pos.y / rack::RACK_GRID_HEIGHT);
            rows[row].push_back({mw, mw->box});
        }
        if (rows.empty()) return;
        const float GAP = 6.f, ROWGAP = 24.f;
        std::vector<Item> placed;
        float y = 0.f, maxW = 0.f;
        for (auto& kv : rows) {
            auto& v = kv.second;
            std::sort(v.begin(), v.end(), [](const Item& a, const Item& b) { return a.r.pos.x < b.r.pos.x; });
            float x = 0.f, rowH = 0.f;
            for (auto& it : v) {
                Item p = it; p.r.pos = rack::math::Vec(x, y);
                placed.push_back(p);
                x += it.r.size.x + GAP; rowH = std::max(rowH, it.r.size.y);
            }
            maxW = std::max(maxW, x - GAP);
            y += rowH + ROWGAP;
        }
        const float totalH = y - ROWGAP;
        const float M = 24.f;
        float sc = std::min((W - 2 * M) / std::max(maxW, 1.f), (H - 2 * M) / std::max(totalH, 1.f));
        const float ox = (W - maxW * sc) * 0.5f, oy = (H - totalH * sc) * 0.5f;

        for (auto& it : placed) {
            float x = ox + it.r.pos.x * sc, yy = oy + it.r.pos.y * sc;
            const RegEntry* re = findFn(it.mw);
            if (re && re->fn && *re->fn) {
                nvgSave(vg);
                nvgTranslate(vg, x, yy);
                nvgScale(vg, sc, sc);
                nvgIntersectScissor(vg, 0, 0, it.r.size.x, it.r.size.y);
                Ctx c{vg, it.r.size, f, re->role, re->role == HERO ? 1.f : 0.25f, it.mw->module};
                (*re->fn)(c);
                nvgRestore(vg);
            } else {
                float cx = x + it.r.size.x * sc * 0.5f, cy = yy + it.r.size.y * sc * 0.5f;
                nvgBeginPath(vg); nvgCircle(vg, cx, cy, 1.5f);
                nvgFillColor(vg, baseColor(0.25f * f)); nvgFill(vg);
            }
        }
    }
};

// Shift+V を受けるだけの部品（Scene に1枚）。前の版の KeyCatcher が先に置かれていても効くように別にした。
struct ModeKeys : rack::widget::Widget {
    void step() override {
        if (parent) box = rack::math::Rect(rack::math::Vec(0, 0), parent->box.size);
        Widget::step();
    }
    void onHoverKey(const HoverKeyEvent& e) override {
        if (e.key == GLFW_KEY_V && e.action == GLFW_PRESS && (e.mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT) {
            rack::widget::Widget* sel = APP->event->getSelectedWidget();
            if (sel && dynamic_cast<rack::ui::TextField*>(sel)) return;
            nextMode();
            e.consume(this);
        }
    }
};

inline void installSky() {
    if (std::getenv("MIYAMELO_VISUAL_SKY")) return;
    if (!APP || !APP->scene || !APP->scene->rack || !APP->scene->rackScroll) return;
    APP->scene->addChild(new ModeKeys);
    APP->scene->addChild(new Sky);
    setenv("MIYAMELO_VISUAL_SKY", "1", 1);
}

// ---- ケーブルの光（ラックに 1 枚だけ置く） ----------------------------------------
// ビジュアル面の間、信号が流れているケーブルを光らせる。暗いケーブルは背景色でほぼ消す。
// 明るさ＝出口の電圧の大きさ（UI の 60fps で読み、ピークを保ってゆっくり落とす）。
// 線の上を光の粒が出口→入口へ流れる。ゲート・トリガーの立ち上がりで入口に波紋。
// ケーブルの形は Rack 本体と同じ（中点を (1-tension)*(150+距離) だけ下げた 2 次ベジェ）。
// どの MIYAMELO プラグインが先に置いても動く（MIYAMELO_CABLE_GLOW で重複防止）。
static constexpr const char* ENV_GLOW = "MIYAMELO_CABLE_GLOW";
// 版（2026-10-27 に 2）。新しい版のプラグインが読まれたら、古い版の光を外して置き直す
// （先に読まれたプラグインの光が残り続けるので、直しても入らなかった）。
// 版を上げる時は struct の名前も変える（別の dylib にある同じ名前の inline 関数が混ざらないように）。
static constexpr const char* ENV_GLOW_VER = "MIYAMELO_CABLE_GLOW_VER";
static constexpr int GLOW_VER = 2;

// ---- 測定用の切り替え（2026-10-27・どこが重いか比べるため）-------------------------------
// ~/Library/Application Support/Rack2/miyamelo-visprofile.txt に書いた言葉で、ビジュアル面の一部を止める。
//   noglow＝ケーブルの光 / nopictures＝全モジュールの絵（drawFn・幕は残る）/ nolayers＝全モジュールの層（幕＋絵）
//   von／voff＝V を入れる／切る（測る時だけ）
//   nopic:<モデルの slug>＝そのモジュールの絵だけ（例 nopic:CHORA・いくつ並べてもよい）/ list＝絵のあるモジュールを log.txt に書く
// ファイルが無い・空＝ふだんどおり。1 秒ごとに読み直すので VCV の再起動は要らない。
// 光の係（CableGlowV2・ラックに1枚）が名簿を使って全プラグインの層に効かせる（古い版のプラグインにも効く）。
enum { PROF_NOGLOW = 1, PROF_NOPICTURES = 2, PROF_NOLAYERS = 4 };

struct CableGlowV2 : rack::widget::Widget {
    struct St { float env = 0.f; float prevV = 0.f; double ripple = -1e9; };
    std::map<int64_t, St> st;
    double lastLayer = -1e9;

    // 操作に一切さわらない：ビジュアル面がオフの間は大きさ 0（マウスの通り道から外す）。
    // オンの間もイベントは何も受けず、消費もしない（下のケーブル・端子・ノブはそのまま動く）。
    void step() override {
        bool on = parent && fade() > 0.001f;
        box = rack::math::Rect(rack::math::Vec(0, 0), on ? parent->box.size : rack::math::Vec(0, 0));
        hidePlugs(fade() > 0.5f);
        profileStep();
        Widget::step();
    }

    // ── 測定用の切り替え ──
    int prof = 0;
    std::string profText;
    double profT = -1e9;
    std::map<std::function<void(const Ctx&)>*, std::function<void(const Ctx&)>> stash;   // 止めている絵
    std::vector<rack::widget::Widget*> hiddenLayers;
    void profileStep() {
        double now = rack::system::getTime();
        if (now - profT < 1.0) return;
        profT = now;
        int want = 0;
        std::string path = rack::asset::user("miyamelo-visprofile.txt");
        std::string text;
        if (FILE* fp = std::fopen(path.c_str(), "r")) {
            char buf[512] = {};
            size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp); buf[n] = 0;
            std::fclose(fp);
            text = buf;
            if (std::strstr(buf, "noglow"))     want |= PROF_NOGLOW;
            if (std::strstr(buf, "nopictures")) want |= PROF_NOPICTURES;
            if (std::strstr(buf, "nolayers"))   want |= PROF_NOLAYERS;
        }
        if (text == profText) return;
        profText = text;
        // 測る時だけ：von／voff で V を入れ切り（画面の外からキーが届かない時用）
        if (text.find("von") != std::string::npos && !isOn()) toggle();
        if (text.find("voff") != std::string::npos && isOn()) toggle();
        auto& reg = registry()->e;
        auto alive = [&](std::function<void(const Ctx&)>* fn) {
            for (auto& r : reg) if (r.fn == fn) return true;
            return false;
        };
        auto slugOf = [](const RegEntry& r) -> std::string {
            return (r.mw && r.mw->model) ? r.mw->model->slug : std::string();
        };
        if (text.find("list") != std::string::npos) {
            std::string names;
            for (auto& r : reg) if (r.fn && (*r.fn || stash.count(r.fn))) names += slugOf(r) + " ";
            INFO("MIYAMELO visprofile pictures: %s", names.c_str());
        }
        // 絵：止めるものは中身を預かって空に（層は細い枠だけ描く）、止めないものは返す
        for (auto& r : reg) {
            if (!r.fn) continue;
            bool stop = (want & PROF_NOPICTURES) || text.find("nopic:" + slugOf(r) + "\n") != std::string::npos
                        || text.find("nopic:" + slugOf(r) + " ") != std::string::npos;
            auto it = stash.find(r.fn);
            if (stop && it == stash.end() && *r.fn) { stash[r.fn] = std::move(*r.fn); *r.fn = nullptr; }
            else if (!stop && it != stash.end()) { *r.fn = std::move(it->second); stash.erase(it); }
        }
        for (auto it = stash.begin(); it != stash.end();) it = alive(it->first) ? std::next(it) : stash.erase(it);
        // 層：drawFn を中に持つ子（＝層）を見えなくする
        if ((want & PROF_NOLAYERS) && !(prof & PROF_NOLAYERS)) {
            for (auto& r : reg) {
                if (!r.mw || !r.fn) continue;
                for (rack::widget::Widget* c : r.mw->children) {
                    uintptr_t a = (uintptr_t)c, f = (uintptr_t)r.fn;
                    if (f > a && f - a < 512 && c->visible) { c->visible = false; hiddenLayers.push_back(c); }
                }
            }
        } else if (!(want & PROF_NOLAYERS) && (prof & PROF_NOLAYERS)) {
            for (auto& r : reg) if (r.mw) for (rack::widget::Widget* c : r.mw->children)
                for (rack::widget::Widget* h : hiddenLayers) if (c == h) c->visible = true;
            hiddenLayers.clear();
        }
        prof = want;
        INFO("MIYAMELO visprofile: [%s] 絵を止めている数 %d", text.c_str(), (int)stash.size());
    }

    // Rack の差し込み口（色付きの丸）はケーブルより上の別の入れ物で描かれ、上から塗っても隠れない。
    // ビジュアル面の間だけ見えなくする（差し込み口は絵だけで、抜き差しは下の端子が受けるので操作は変わらない）。
    // 戻すのは自分が隠した時だけ（Rack が自分で隠している物には触らない）。
    bool hid = false;
    void hidePlugs(bool hide) {
        if (!hide && !hid) return;
        if (!APP || !APP->scene || !APP->scene->rack) return;
        for (rack::app::CableWidget* cw : APP->scene->rack->getCables()) {
            if (!cw || !cw->isComplete()) continue;
            for (rack::app::PlugWidget* p : {cw->inputPlug, cw->outputPlug}) if (p) p->visible = !hide;
        }
        hid = hide;
    }
    void onHover(const HoverEvent&) override {}
    void onButton(const ButtonEvent&) override {}
    void onHoverKey(const HoverKeyEvent&) override {}
    void onHoverText(const HoverTextEvent&) override {}
    void onHoverScroll(const HoverScrollEvent&) override {}
    void onDragHover(const DragHoverEvent&) override {}
    void onPathDrop(const PathDropEvent&) override {}
    void draw(const DrawArgs& args) override {
        // drawLayer(1) が呼ばれない作りの時だけ、ここで描く（保険）
        if (rack::system::getTime() - lastLayer > 0.5) paint(args);
    }
    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer != 1) return;
        lastLayer = rack::system::getTime();
        paint(args);
    }

    static rack::math::Vec bez(rack::math::Vec a, rack::math::Vec c, rack::math::Vec b, float t) {
        float u = 1.f - t;
        return a.mult(u * u).plus(c.mult(2.f * u * t)).plus(b.mult(t * t));
    }

    void paint(const DrawArgs& args) {
        if (prof & PROF_NOGLOW) return;
        float f = fade();
        if (f <= 0.001f || !APP || !APP->scene || !APP->scene->rack) return;
        NVGcontext* vg = args.vg;
        const double now = rack::system::getTime();
        const float tension = rack::settings::cableTension;
        std::map<int64_t, St> next;
        struct Item { rack::math::Vec p1, p2, a, mid, b; float lvl; double ripple; int64_t id; };
        std::vector<Item> items;

        for (rack::app::CableWidget* cw : APP->scene->rack->getCables()) {
            if (!cw || !cw->isComplete()) continue;
            rack::engine::Cable* cab = cw->getCable();
            if (!cab || !cab->outputModule || cab->outputId < 0) continue;
            rack::engine::Output& out = cab->outputModule->outputs[cab->outputId];
            float v = 0.f;
            int ch = std::max(1, out.getChannels());
            for (int i = 0; i < ch; i++) v = std::max(v, std::fabs(out.getVoltage(i)));
            if (!std::isfinite(v)) v = 0.f;

            St s = st.count(cab->id) ? st[cab->id] : St{};
            s.env = std::max(v, s.env * 0.92f);
            float raw = out.getVoltage(0);
            if (s.prevV < 1.f && raw >= 1.f) s.ripple = now;      // 立ち上がり
            s.prevV = raw;
            next[cab->id] = s;

            // Rack 本体と同じ形
            rack::math::Vec p1 = cw->getOutputPos(), p2 = cw->getInputPos();
            float dist = p1.minus(p2).norm();
            rack::math::Vec slump(0.f, (1.f - tension) * (150.f + dist));
            rack::math::Vec mid = p1.plus(p2).div(2.f).plus(slump);
            rack::math::Vec a = p1.plus(mid.minus(p1).normalize().mult(13.f));
            rack::math::Vec b = p2.plus(mid.minus(p2).normalize().mult(13.f));
            items.push_back({p1, p2, a, mid, b, rack::clamp(s.env / 5.f, 0.f, 1.f), s.ripple, cab->id});
        }
        st.swap(next);   // 消えたケーブルの記録は捨てる

        // 1回目：元のケーブルと差し込み口（Rack の色付きの丸い頭・33px）を背景色で沈める。
        // 全部沈めてから光らせる（あとのケーブルの沈めで、前のケーブルの光が欠けないように）。
        // 線は全部を1つの道にして1回で描く（描く回数を減らす・2026-10-27）。
        nvgBeginPath(vg);
        for (const Item& it : items) { nvgMoveTo(vg, it.a.x, it.a.y); nvgQuadTo(vg, it.mid.x, it.mid.y, it.b.x, it.b.y); }
        nvgStrokeColor(vg, bgColor(0.85f * f)); nvgStrokeWidth(vg, 7.f); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
        for (const Item& it : items) {
            for (rack::math::Vec p : {it.p1, it.p2}) {
                NVGpaint g = nvgRadialGradient(vg, p.x, p.y, PLUG_R - 2.f, PLUG_R + 2.f, bgColor(f), bgColor(0.f));
                nvgBeginPath(vg); nvgCircle(vg, p.x, p.y, PLUG_R + 2.f); nvgFillPaint(vg, g); nvgFill(vg);
            }
        }

        // 2回目：光。流れていないケーブルの細い影と結晶は、全部集めて最後に1回ずつ描く
        std::vector<const Item*> idleItems;
        for (const Item& it : items) {
            float lvl = it.lvl;
            bool idle = lvl < 0.01f;
            float age0 = (float)(now - it.ripple);
            if (idle && !(age0 >= 0.f && age0 < 1.6f)) { idleItems.push_back(&it); continue; }
            // 線は結晶の芯のすぐ外から（Rack の線は差し込み口から 13px 離れて始まるので、その間をまっすぐつなぐ）
            rack::math::Vec s1 = it.p1.plus(it.a.minus(it.p1).normalize().mult(2.f));
            rack::math::Vec s2 = it.p2.plus(it.b.minus(it.p2).normalize().mult(2.f));
            nvgBeginPath(vg); nvgMoveTo(vg, s1.x, s1.y); nvgLineTo(vg, it.a.x, it.a.y);
            nvgQuadTo(vg, it.mid.x, it.mid.y, it.b.x, it.b.y); nvgLineTo(vg, s2.x, s2.y);
            nvgLineCap(vg, NVG_ROUND); nvgLineJoin(vg, NVG_ROUND);
            if (idle) {                                            // 流れていない＝ごく細い影だけ
                nvgStrokeColor(vg, baseColor(0.06f * f)); nvgStrokeWidth(vg, 0.8f); nvgStroke(vg);
            } else {
                // にじみ（太く薄く）＋芯（細く明るく）
                nvgStrokeColor(vg, baseColor(0.08f * lvl * f)); nvgStrokeWidth(vg, 7.f); nvgStroke(vg);
                nvgStrokeColor(vg, baseColor((0.22f + 0.5f * lvl) * f)); nvgStrokeWidth(vg, 1.1f); nvgStroke(vg);

                // 光の粒：出口→入口
                const int N = 4;
                float speed = 0.3f + 0.4f * lvl;
                for (int i = 0; i < N; i++) {
                    float t = std::fmod((float)(now * speed) + (float)i / N + (float)(it.id % 97) * 0.013f, 1.f);
                    rack::math::Vec q = bez(it.a, it.mid, it.b, t);
                    float r = 2.f + 2.5f * lvl;
                    NVGpaint g = nvgRadialGradient(vg, q.x, q.y, 0.f, r, baseColor(0.8f * lvl * f), baseColor(0.f));
                    nvgBeginPath(vg); nvgCircle(vg, q.x, q.y, r); nvgFillPaint(vg, g); nvgFill(vg);
                }
            }

            // 両端の結晶。ゲート・トリガーが来ると、入口の結晶の光の暈がふくらんで引く（輪は出さない）
            float age = (float)(now - it.ripple), bloom = 0.f;
            if (age >= 0.f && age < 1.6f) {
                float k = age / 1.6f;
                bloom = std::min(1.f, k / 0.1f) * (1.f - k) * (1.f - k);
            }
            crystal(vg, it.p1, lvl, idle, 0.f, f);
            crystal(vg, it.p2, lvl, idle, bloom, f);
        }

        // 流れていないケーブル：細い影（1回）＋両端の小さな結晶（縦横で1回・斜めで1回）。
        // 暈は明るさ 0 なので描かない（前も透明だった）。
        if (!idleItems.empty()) {
            nvgBeginPath(vg);
            for (const Item* it : idleItems) {
                rack::math::Vec s1 = it->p1.plus(it->a.minus(it->p1).normalize().mult(2.f));
                rack::math::Vec s2 = it->p2.plus(it->b.minus(it->p2).normalize().mult(2.f));
                nvgMoveTo(vg, s1.x, s1.y); nvgLineTo(vg, it->a.x, it->a.y);
                nvgQuadTo(vg, it->mid.x, it->mid.y, it->b.x, it->b.y); nvgLineTo(vg, s2.x, s2.y);
            }
            nvgLineCap(vg, NVG_ROUND); nvgLineJoin(vg, NVG_ROUND);
            nvgStrokeColor(vg, baseColor(0.06f * f)); nvgStrokeWidth(vg, 0.8f); nvgStroke(vg);
            const float L = 1.6f, w = 0.7f, l2 = 0.8f;
            nvgBeginPath(vg);
            for (const Item* it : idleItems) for (rack::math::Vec p : {it->p1, it->p2}) {
                diamondPath(vg, p, L, w, 0.f); diamondPath(vg, p, L, w, (float)M_PI / 2.f);
            }
            nvgFillColor(vg, baseColor(0.12f * f)); nvgFill(vg);
            nvgBeginPath(vg);
            for (const Item* it : idleItems) for (rack::math::Vec p : {it->p1, it->p2}) {
                diamondPath(vg, p, l2, 0.6f * w, (float)M_PI / 4.f); diamondPath(vg, p, l2, 0.6f * w, -(float)M_PI / 4.f);
            }
            nvgFillColor(vg, baseColor(0.12f * 0.75f * f)); nvgFill(vg);
        }
    }

    // 八つの角の結晶：縦横に長い光2本＋斜めに短い光2本。暈の明るさ＝音の強さ（＋トリガーのふくらみ）
    static void diamondPath(NVGcontext* vg, rack::math::Vec p, float len, float w, float rot) {
        float c = std::cos(rot), s = std::sin(rot);
        auto P = [&](float x, float y) { return rack::math::Vec(p.x + x * c - y * s, p.y + x * s + y * c); };
        rack::math::Vec q0 = P(len, 0), q1 = P(0, w), q2 = P(-len, 0), q3 = P(0, -w);
        nvgMoveTo(vg, q0.x, q0.y); nvgLineTo(vg, q1.x, q1.y); nvgLineTo(vg, q2.x, q2.y);
        nvgLineTo(vg, q3.x, q3.y); nvgClosePath(vg);
    }
    static void diamond(NVGcontext* vg, rack::math::Vec p, float len, float w, float rot) {
        nvgBeginPath(vg); diamondPath(vg, p, len, w, rot); nvgFill(vg);
    }
    static void crystal(NVGcontext* vg, rack::math::Vec p, float lvl, bool idle, float bloom, float f) {
        // ふだんは小さな光の点。トリガーでふくらんだ時だけ、光が伸びて結晶になる
        float r = 5.f + 9.f * bloom;
        float ga = (0.22f * lvl + 0.35f * bloom) * f;
        if (ga > 0.002f) {                                 // 透明な暈は描かない（見た目は同じ）
            NVGpaint g = nvgRadialGradient(vg, p.x, p.y, 0.f, r, baseColor(ga), baseColor(0.f));
            nvgBeginPath(vg); nvgCircle(vg, p.x, p.y, r); nvgFillPaint(vg, g); nvgFill(vg);
        }
        float a = idle ? 0.12f : 0.35f + 0.5f * lvl;
        float L = 1.6f + 2.8f * bloom, w = 0.7f + 0.3f * bloom, l2 = 0.8f + 1.3f * bloom;
        nvgFillColor(vg, baseColor(a * f));
        diamond(vg, p, L, w, 0.f);
        diamond(vg, p, L, w, (float)M_PI / 2.f);
        nvgFillColor(vg, baseColor(a * 0.75f * f));
        diamond(vg, p, l2, 0.6f * w, (float)M_PI / 4.f);
        diamond(vg, p, l2, 0.6f * w, -(float)M_PI / 4.f);
    }
    static constexpr float PLUG_R = 16.5f;   // Rack の Plug.svg（33px）の半径
};

// 置いた部品の住所を環境変数に残し、まだラックの子として生きているかを毎回確かめる
// （パッチの読み直しなどで外れていたら置き直す）。モジュールが作られるたびに呼ばれる。
inline void installCableGlow() {
    if (!APP || !APP->scene || !APP->scene->rack) return;
    rack::widget::Widget* rack = APP->scene->rack;
    if (const char* v = std::getenv(ENV_GLOW)) {
        auto* w = reinterpret_cast<rack::widget::Widget*>(std::strtoull(v, nullptr, 16));
        const char* vv = std::getenv(ENV_GLOW_VER);
        int ver = vv ? std::atoi(vv) : 1;
        for (rack::widget::Widget* c : rack->children) if (c == w) {
            if (ver >= GLOW_VER) return;
            w->requestDelete();                        // 古い版の光を外す（次の step で消える）
            break;
        }
    }
    auto* g = new CableGlowV2;
    g->hid = true;                                     // 古い版が隠した差し込み口を、オフなら最初の step で戻す
    rack->addChild(g);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long)(uintptr_t)g);
    setenv(ENV_GLOW, buf, 1);
    std::snprintf(buf, sizeof(buf), "%d", GLOW_VER);
    setenv(ENV_GLOW_VER, buf, 1);
}

// ---- 各モジュールにかぶせる層 ---------------------------------------------------
struct Layer : rack::widget::Widget {
    Role role = HERO;
    std::function<void(const Ctx&)> drawFn;   // 中身（あとで各モジュールが足す）
    rack::app::ModuleWidget* owner = nullptr;
    ~Layer() override {                       // 名簿から外す（外さないと ② が消えたモジュールを描いて落ちる）
        auto& v = registry()->e;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const RegEntry& r) { return r.fn == &drawFn; }), v.end());
    }
    // クリックは一切受けない（ダブルクリックの切り替えは KeyCatcher が見る）。
    // ビジュアル面がオフの間は大きさを 0 にして、マウス操作の通り道から完全に外す。
    void step() override {
        bool on = parent && fade() > 0.001f;
        box = rack::math::Rect(rack::math::Vec(0, 0),
                               on ? parent->box.size : rack::math::Vec(0, 0));
        Widget::step();
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer != 1) return;
        if (!std::isfinite(box.size.x) || !std::isfinite(box.size.y) ||
            box.size.x <= 0.f || box.size.y <= 0.f) return;
        auto* mw = static_cast<rack::app::ModuleWidget*>(parent);
        if (!mw || !mw->module) return;   // モジュールブラウザのプレビューは対象外
        float f = fade();
        if (f <= 0.001f) return;
        NVGcontext* vg = args.vg;
        const float W = box.size.x, H = box.size.y;

        // 元の盤面を背景色で覆う（layer 1 なのでパネルの発光文字も隠れる）
        nvgBeginPath(vg);
        nvgRect(vg, 0.f, 0.f, W, H);
        nvgFillColor(vg, bgColor(f));
        nvgFill(vg);

        Ctx c{vg, box.size, f, role, role == HERO ? 1.f : 0.25f, mw->module};

        if (drawFn) {
            nvgSave(vg);
            drawFn(c);
            nvgRestore(vg);
        } else {
            // 中身が未実装の間の目印：細い枠だけ（主役は少し明るく）
            nvgBeginPath(vg);
            nvgRect(vg, 2.5f, 2.5f, W - 5.f, H - 5.f);
            nvgStrokeColor(vg, c.color(0.35f));
            nvgStrokeWidth(vg, 0.8f);
            nvgStroke(vg);
        }
    }
};

// ModuleWidget のコンストラクタの最後で呼ぶ（全子ウィジェットより上に載せるため）
inline Layer* attach(rack::app::ModuleWidget* mw, Role role) {
    installKeyCatcher();
    installCableGlow();
    installSky();
    Layer* l = new Layer;
    l->role = role;
    l->owner = mw;
    registry()->e.push_back({mw, &l->drawFn, role, REG_VER});
    l->box.size = mw->box.size;
    mw->addChild(l);
    return l;
}

} // namespace visual
} // namespace miyamelo
