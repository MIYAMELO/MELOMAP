#include "plugin.hpp"
#include "osc/OSCReceiver.hpp"
#include "osc/OSCMessage.hpp"
#include "oscpack/ip/UdpSocket.h"        // feedback sender (no outbound serializer in bundle)
#include "oscpack/ip/IpEndpointName.h"
#include "oscmap_expander.hpp"           // MELOMAP CV expander message (chainable CV output)
#include <osdialog.h>

#include <unordered_map>
#include <algorithm>
#include <fstream>
#include <set>
#include <mutex>
#include <deque>
#include <ctime>
#include <cstring>
#include <cstdint>
#include <cmath>
#ifdef ARCH_WIN                // 適用ACK の生 UDP 送信（MmAckTx）用。Windows は winsock（VCV Library の Windows 版ビルド用・2026-11-27）
#include <winsock2.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#endif
#include "visual_mode.hpp"

namespace MiyaMelo {

// ── MIYAMELO Lunar Crystal ─────────────────────────────────────────────────
static constexpr float MLW = 420.f;   // 28 HP
static constexpr float MLH = 380.f;   // 3U

static inline NVGcolor ML_BG()      { return nvgRGB(  3,   3,  10); }
static inline NVGcolor ML_MOON()    { return nvgRGB(200, 224, 255); }
static inline NVGcolor ML_CRYSTAL() { return nvgRGB( 88, 216, 240); }
static inline NVGcolor ML_MIYA()    { return nvgRGB(  0, 229, 204); }
static inline NVGcolor ML_GOLD()    { return nvgRGB(255, 208,  85); }
static inline NVGcolor ML_RUBY()    { return nvgRGB(255,  64, 112); }  // #ff4070 警告/削除 (REC ルビー)

static void mlGlowText(NVGcontext* vg, float x, float y, const char* s,
                       NVGcolor col, float ib, float ia, float ob, float oa) {
    NVGcolor g1=col; g1.a=oa; NVGcolor g2=col; g2.a=ia;
    nvgFontBlur(vg,ob); nvgFillColor(vg,g1); nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,ib); nvgFillColor(vg,g2); nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,0.f); nvgFillColor(vg,col); nvgText(vg,x,y,s,nullptr);
}
static void mlMoonText(NVGcontext* vg, float x, float y, const char* s)
    { mlGlowText(vg,x,y,s, ML_MOON(),    7.f,0.70f, 22.f,0.42f); }
static void mlCrystalText(NVGcontext* vg, float x, float y, const char* s)
    { mlGlowText(vg,x,y,s, ML_CRYSTAL(), 7.f,0.67f, 20.f,0.38f); }
static void mlMiyaText(NVGcontext* vg, float x, float y, const char* s)
    { mlGlowText(vg,x,y,s, ML_MIYA(),    7.f,0.67f, 16.f,0.28f); }
static void mlCrystalDim(NVGcontext* vg, float x, float y, const char* s) {
    NVGcolor col=ML_CRYSTAL(); col.a=0.45f;
    NVGcolor g=col; g.a=0.20f;
    nvgFontBlur(vg,5.f); nvgFillColor(vg,g); nvgText(vg,x,y,s,nullptr);
    nvgFontBlur(vg,0.f); nvgFillColor(vg,col); nvgText(vg,x,y,s,nullptr);
}
// ─────────────────────────────────────────────────────────────────────────────

// Default settings
static const std::string DEFAULT_IP = "127.0.0.1";
static const std::string DEFAULT_PORT = "9001";  // MeloMap 標準受信ポート（CLAUDE.md OSC 構成表に準拠）

// OSC Entry - stores one OSC path/folder and its mapping
struct OSCEntry {
    enum Type { ENTRY, FOLDER };
    Type type = ENTRY;

    // Entry fields (for ENTRY type - OSC mappings)
    std::string path;              // OSC address (e.g., "/synth/cutoff")
    float value = 0.0f;            // Current value (normalized 0.0-1.0)
    int64_t targetModuleId = -1;   // Target module ID (-1 = unmapped)
    int targetParamId = -1;        // Target parameter ID
    uint64_t lastUpdateFrame = 0;  // Frame when last updated (for activity indicator)
    bool isActive = false;         // Recently received data
    bool needsCleanup = false;     // Deferred cleanup flag (set by audio thread, cleared by UI thread)
    bool isDirty = false;          // True when value needs to be applied to parameter
    float lastFeedbackValue = -1.f; // Last value sent back as feedback (echo suppression; -1 = never sent)
    double lastAckMs = -1.0;       // 最後に /mmack を送った時刻（2秒に1回へ間引く。-1=未送信）

    // Folder fields
    int parentFolderId = -1;       // -1 = root level
    int folderId = -1;             // Unique folder ID (only for FOLDER type, -1 for entries)
    std::string folderName;        // Display name (only for FOLDER type)

    bool isMapped() const { return type == ENTRY && targetModuleId >= 0 && targetParamId >= 0; }
    bool isFolder() const { return type == FOLDER; }
    bool isOSCEntry() const { return type == ENTRY; }
};

// Lightweight snapshot for undo/redo (captures structural state only)
struct UndoSnapshot {
    struct EntrySnapshot {
        OSCEntry::Type type;
        std::string path;
        float value;
        int64_t targetModuleId;
        int targetParamId;
        int parentFolderId;
        int folderId;
        std::string folderName;
    };
    std::vector<EntrySnapshot> entries;
    int currentFolderId;
    int nextFolderUniqueId;
};

// Forward declarations
struct OSCMapModule;
struct OSCMapWidget;

// ── 適用ACK の送信（KARENO へ生 UDP・非ブロッキング・送りっぱなし）──────────────
// CHORA / AION の逆 OSC 送信（ChoraOscTx）と同じ作り。oscpack は受信専用で
// バンドルされているので、送信は 40 行の生 UDP で足りる。宛先は Bridge の
// フィードバック受信ポート 127.0.0.1:7002（Bridge が WS で全クライアントへ配る）。
struct MmAckTx {
#ifdef ARCH_WIN
    SOCKET fd = INVALID_SOCKET;
    bool ok() const { return fd != INVALID_SOCKET; }
#else
    int fd = -1;
    bool ok() const { return fd >= 0; }
#endif
    struct sockaddr_in dst;
    void ensure() {
        if (ok()) return;
#ifdef ARCH_WIN
        WSADATA wsa; ::WSAStartup(MAKEWORD(2, 2), &wsa);   // 参照カウント式なので重ねて呼んでよい
        fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (!ok()) return;
        u_long nb = 1; ::ioctlsocket(fd, FIONBIO, &nb);
#else
        fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (!ok()) return;
        int fl = ::fcntl(fd, F_GETFL, 0);
        if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
#endif
        std::memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port   = htons(7002);
        dst.sin_addr.s_addr = ::inet_addr("127.0.0.1");
    }
    void send1(const char* path, float v) {
        ensure();
        if (!ok()) return;
        uint8_t buf[256];
        int p = 0;
        int alen = (int)std::strlen(path);
        if (alen + 24 > (int)sizeof(buf)) return;          // 長すぎるパスは黙って捨てる
        for (int i = 0; i < alen; i++) buf[p++] = (uint8_t)path[i];
        buf[p++] = 0; while (p & 3) buf[p++] = 0;
        buf[p++] = ','; buf[p++] = 'f';
        buf[p++] = 0; while (p & 3) buf[p++] = 0;
        uint32_t bits; std::memcpy(&bits, &v, 4);
        buf[p++] = (bits >> 24) & 0xff; buf[p++] = (bits >> 16) & 0xff;
        buf[p++] = (bits >>  8) & 0xff; buf[p++] =  bits        & 0xff;
#ifdef ARCH_WIN
        ::sendto(fd, (const char*)buf, p, 0, (struct sockaddr*)&dst, sizeof(dst));
#else
        ::sendto(fd, buf, (size_t)p, 0, (struct sockaddr*)&dst, sizeof(dst));
#endif
    }
};

//-----------------------------------------------------------------------------
// Module
//-----------------------------------------------------------------------------

struct OSCMapModule : Module, public OSCMapCVSource {
    enum ParamIds {
        NUM_PARAMS
    };
    enum InputIds {
        NUM_INPUTS
    };
    enum OutputIds {
        NUM_OUTPUTS
    };
    enum LightIds {
        LIGHT_RECV,
        LIGHT_MAPPING,
        NUM_LIGHTS
    };

    // OSC Reception
    OSCReceiver oscReceiver;
    std::string ipAddress = DEFAULT_IP;
    std::string port = DEFAULT_PORT;
    bool receiving = false;  // false で初期化。startReceiver() が成功したら true になる
    // 受信開始は process() に遅延させる（コンストラクタ/ dataFromJson で start/stop を
    // 競合させると oscpack の Run() 前に AsynchronousBreak が消え、join が永久ハングする）。
    bool receiverStartPending = true;  // 新規追加/ロード後に step() が一度だけ起動する
    uint64_t uiFrame = 0;              // step() 駆動フレームカウンタ（pumpOSC のタイミング基準）

    // OSC Feedback (VCV パラメータ変化 -> OSC -> Bridge :7002 -> KARENO)
    static constexpr int FEEDBACK_PORT = 7002;
    UdpSocket* feedbackSocket = nullptr;  // 127.0.0.1:FEEDBACK_PORT へ遅延接続して使い回す

    // OSC Entries - unlimited, stored in vector
    std::vector<OSCEntry> entries;
    std::unordered_map<std::string, std::vector<size_t>> pathToIndex;  // O(1) OSC path lookup, multiple entries per path

    // Search filter
    std::string searchFilter;

    // Mapping state
    bool mappingMode = false;
    int selectedEntryIndex = -1;  // Which entry is selected for mapping

    // Edit mode (shows delete buttons)
    bool editMode = false;

    // Folder navigation
    int currentFolderId = -1;      // -1 = root. The folder currently being viewed
    int nextFolderUniqueId = 0;    // Counter for generating unique folder IDs

    // Multi-select state
    std::set<int> selectedEntries;  // Set of selected entry indices for multi-operations
    int lastCheckboxClickIndex = -1;  // Last clicked checkbox index for shift-range selection

    // Clipboard for copy-paste
    std::vector<std::string> clipboard;              // OSC paths of copied entries
    int clipboardSourceFolderId = -1;                // Folder the entries were copied from
    int clipboardSourceLastIndex = -1;               // Index of last copied entry (insertion anchor)
    std::string clipboardSourceAnchorPath;           // Path at anchor index (stale-index detection)

    // Folder clipboard — whole-folder copy (structure + OSC paths only, no mappings/values)
    // parent-before-child order: each node knows its localId and its parent's localId.
    struct FolderClip { bool isFolder; std::string text; int localId; int parentLocalId; };
    std::vector<FolderClip> folderClipboard;
    std::string folderClipboardName;                 // root folder name (menu label)

    // Undo/redo stacks
    static const int MAX_UNDO_STEPS = 20;
    std::deque<UndoSnapshot> undoStack;
    std::deque<UndoSnapshot> redoStack;  // No size limit on redo

    // OSC Monitor state
    bool monitorActive = false;  // True while monitor dialog is open
    static const int MONITOR_MAX_ENTRIES = 50;
    struct MonitorEntry {
        std::string address;
        std::string args;
        float firstFloatValue = -1.f;  // First float arg value (0..1 range), -1 if none
        bool hasFloat = false;         // Whether this message had a float arg
    };
    std::vector<MonitorEntry> monitorLog;  // Rolling log of recent messages
    std::mutex monitorMutex;  // Protects monitorLog from audio/UI thread races

    MmAckTx ackTx;            // 適用ACK（/mmack<path>）の送信。applyMapping から使う

    // Hover state for highlighting target modules
    int64_t hoveredMappingModuleId = -1;

    // ParamHandles for tracking mapped parameters
    std::vector<ParamHandle*> paramHandles;

    // Processing rate dividers
    dsp::ClockDivider processDivider;
    dsp::ClockDivider lightDivider;

    // Receiver health check (auto-restart after sleep)
    int receiverRestartCooldown = 0;
    static const int RECEIVER_RESTART_COOLDOWN_FRAMES = 512;

    // ── MELOMAP CV expander (right side) ──────────────────────────────────
    // cvSnapshot mirrors {path,value} of every entry. It is refreshed on the UI
    // thread (pumpOSC) and read directly by a MELOMAP CV expander on the audio
    // thread via cvSource() — same direct-access pattern as MIXER → EXP4.
    OSCMapCVMessage cvSnapshot;

    const OSCMapCVMessage* cvSource() override { return &cvSnapshot; }

    // Fill the CV snapshot from current entries (UI thread only).
    void fillCVSnapshot() {
        int n = static_cast<int>(entries.size());
        if (n > OSCMapCVMessage::MAX_SLOTS) n = OSCMapCVMessage::MAX_SLOTS;
        for (int i = 0; i < n; i++) {
            const OSCEntry& e = entries[i];
            OSCMapCVMessage::Slot& s = cvSnapshot.slots[i];
            if (e.type == OSCEntry::ENTRY) {
                std::strncpy(s.path, e.path.c_str(), OSCMapCVMessage::PATH_LEN - 1);
                s.path[OSCMapCVMessage::PATH_LEN - 1] = '\0';
                s.value  = e.value;
                s.active = e.isActive;
            } else {
                s.path[0] = '\0';   // folders have no CV value
                s.value   = 0.f;
                s.active  = false;
            }
        }
        cvSnapshot.count     = n;
        cvSnapshot.connected = true;
    }

    OSCMapModule() {
        config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);

        processDivider.setDivision(256);   // ~172 Hz at 44.1kHz
        lightDivider.setDivision(2048);    // ~21 Hz

        // 受信はコンストラクタでは起動しない（process() が receiverStartPending を見て一度だけ起動）。
        // ここで起動して dataFromJson が直後に stop すると Run() 前の break 消失でハングする。
    }

    ~OSCMapModule() {
        // Remove all param handles
        for (auto* handle : paramHandles) {
            if (handle) {
                if (APP->engine) APP->engine->removeParamHandle(handle);
                delete handle;
            }
        }
        paramHandles.clear();
        if (feedbackSocket) { delete feedbackSocket; feedbackSocket = nullptr; }
    }

    void onReset() override {
        stopReceiver();
        ipAddress = DEFAULT_IP;
        port = DEFAULT_PORT;
        clearAllEntries();
        mappingMode = false;
        editMode = false;
        selectedEntryIndex = -1;
        selectedEntries.clear();
        searchFilter.clear();
        undoStack.clear();
        redoStack.clear();
    }

    //-------------------------------------------------------------------------
    // Receiver control
    //-------------------------------------------------------------------------

    void startReceiver() {
        if (receiving) { INFO("[MELOMAP] startReceiver: already receiving, skip"); return; }

        int portNum = 0;
        try {
            portNum = std::stoi(port);
        } catch (...) {
            WARN("[MELOMAP] startReceiver: stoi failed for port='%s'", port.c_str());
            return;
        }

        if (portNum < 1024 || portNum > 65535) {
            WARN("[MELOMAP] startReceiver: port out of range %d (from '%s')", portNum, port.c_str());
            return;
        }

        receiving = oscReceiver.start(portNum);
        INFO("[MELOMAP] startReceiver: oscReceiver.start(%d) -> %s", portNum, receiving ? "OK" : "FAIL");

        if (!receiving) {
            // 起動失敗（ポート占有中など）→ 自動再試行ループを有効化
            // SO_REUSEPORT により通常は即成功するはずだが、念のため
            receiverRestartCooldown = RECEIVER_RESTART_COOLDOWN_FRAMES;
        }
    }

    void stopReceiver() {
        oscReceiver.stop();
        receiving = false;
    }

    void toggleReceiver() {
        // receiving=true でも実際のスレッドが動いていなければ「起動」として扱う
        bool actuallyRunning = receiving && oscReceiver.isRunning();
        if (actuallyRunning) {
            stopReceiver();   // 本当に動いている → 停止
        } else {
            receiving = false;  // 幽霊ON状態をリセット
            startReceiver();    // 起動（SO_REUSEPORT で再バインド可能）
        }
    }

    // Restart receiver after an IP/port change.
    //
    // 旧実装は `if (receiving)` でガードしていたが、これが受信を殺す原因だった:
    // Port フィールドの onChange は1文字ごとに発火する（onSelectText）。
    // 例えば 9000→9001 と打ち替えると途中で "9"/"90"/"900" を経由する。
    // "9" の時点で stopReceiver() が receiving=false にし、startReceiver() は
    // portNum<1024 で早期 return（bind せず）→ 以降 receiving==false なので
    // 残りのキー入力（最終的な "9001" 含む）が全て無視され、二度と起動しない。
    //
    // → 受信中かどうかに関わらず必ず張り直す。起動自体は process() に集約して
    //   「start 直後に stop」の競合（oscpack の break 消失ハング）を避ける。
    void restartReceiver() {
        stopReceiver();               // 現在のバインドを解除（未起動なら no-op）
        receiverStartPending = true;  // 次の process() で新しい port に張り直す
    }

    //-------------------------------------------------------------------------
    // Entry management
    //-------------------------------------------------------------------------

    // Add a new OSC entry with the given path (in current folder)
    // Multiple entries with the same path are allowed (for mapping one OSC message to multiple parameters)
    int addEntry(const std::string& oscPath) {
        // Create new entry
        OSCEntry entry;
        entry.path = oscPath;
        entry.parentFolderId = currentFolderId;  // Place in current folder

        size_t index = entries.size();
        entries.push_back(entry);
        pathToIndex[oscPath].push_back(index);

        // Create param handle for this entry
        ParamHandle* handle = new ParamHandle();
        handle->color = ML_CRYSTAL();  // crystal indicator
        if (APP->engine) APP->engine->addParamHandle(handle);
        paramHandles.push_back(handle);

        return static_cast<int>(index);
    }

    // Remove an entry by index
    void removeEntry(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;

        // If it's a folder, recursively remove contents first
        if (entries[index].isFolder()) {
            removeFolder(index);
            return;
        }

        // Clear mapping first
        clearMapping(index);

        // Remove param handle (may be nullptr for folders, but entries always have one)
        if (paramHandles[index]) {
            if (APP->engine) APP->engine->removeParamHandle(paramHandles[index]);
            delete paramHandles[index];
        }

        // Remove from vectors (this invalidates indices after this point!)
        entries.erase(entries.begin() + index);
        paramHandles.erase(paramHandles.begin() + index);

        // Rebuild lookup indexes
        rebuildPathToIndex();

        // Adjust selected index if needed
        if (selectedEntryIndex == index) {
            selectedEntryIndex = -1;
        } else if (selectedEntryIndex > index) {
            selectedEntryIndex--;
        }
    }

    // Reorder an entry from fromIndex to toIndex, keeping entries and paramHandles in sync
    void reorderEntry(int fromIndex, int toIndex) {
        int count = static_cast<int>(entries.size());
        if (fromIndex < 0 || fromIndex >= count || toIndex < 0 || toIndex >= count) return;
        if (fromIndex == toIndex) return;

        if (fromIndex < toIndex) {
            // Moving down: rotate [from, to+1) left by 1
            std::rotate(entries.begin() + fromIndex, entries.begin() + fromIndex + 1, entries.begin() + toIndex + 1);
            std::rotate(paramHandles.begin() + fromIndex, paramHandles.begin() + fromIndex + 1, paramHandles.begin() + toIndex + 1);
        } else {
            // Moving up: rotate [to, from+1) right by 1
            std::rotate(entries.begin() + toIndex, entries.begin() + fromIndex, entries.begin() + fromIndex + 1);
            std::rotate(paramHandles.begin() + toIndex, paramHandles.begin() + fromIndex, paramHandles.begin() + fromIndex + 1);
        }

        // Rebuild lookup indexes
        rebuildPathToIndex();

        // Adjust selectedEntryIndex
        if (selectedEntryIndex == fromIndex) {
            selectedEntryIndex = toIndex;
        } else if (fromIndex < toIndex && selectedEntryIndex > fromIndex && selectedEntryIndex <= toIndex) {
            selectedEntryIndex--;
        } else if (fromIndex > toIndex && selectedEntryIndex >= toIndex && selectedEntryIndex < fromIndex) {
            selectedEntryIndex++;
        }
    }

    // Clear all entries
    void clearAllEntries() {
        for (auto* handle : paramHandles) {
            if (handle) {
                if (APP->engine) APP->engine->removeParamHandle(handle);
                delete handle;
            }
        }
        paramHandles.clear();
        entries.clear();
        pathToIndex.clear();
        selectedEntryIndex = -1;
        selectedEntries.clear();
        currentFolderId = -1;
        nextFolderUniqueId = 0;
        clipboardSourceFolderId = -1;
        clipboardSourceLastIndex = -1;
        clipboardSourceAnchorPath.clear();
    }

    // Find all entry indices matching a path
    std::vector<size_t> findEntriesByPath(const std::string& path) {
        auto it = pathToIndex.find(path);
        if (it != pathToIndex.end()) {
            return it->second;
        }
        return {};
    }

    // Rebuild pathToIndex from entries vector
    void rebuildPathToIndex() {
        pathToIndex.clear();
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].type == OSCEntry::ENTRY) {
                pathToIndex[entries[i].path].push_back(i);
            }
        }
    }

    //-------------------------------------------------------------------------
    // Folder management
    //-------------------------------------------------------------------------

    // Add a new folder in the current folder
    int addFolder(const std::string& name) {
        OSCEntry entry;
        entry.type = OSCEntry::FOLDER;
        entry.folderName = name;
        entry.folderId = nextFolderUniqueId++;
        entry.parentFolderId = currentFolderId;

        size_t index = entries.size();
        entries.push_back(entry);

        // Folders don't have param handles - push nullptr
        paramHandles.push_back(nullptr);

        return static_cast<int>(index);
    }

    // Remove a folder and all its contents recursively
    void removeFolder(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;
        if (!entries[index].isFolder()) return;

        int fId = entries[index].folderId;

        // Check BEFORE deletion if we're viewing this folder or a subfolder of it
        bool needsNavigateToRoot = (currentFolderId == fId) || isFolderDescendant(currentFolderId, fId);

        // Collect all indices to remove (children first, then the folder itself)
        std::vector<int> toRemove;
        collectFolderContents(fId, toRemove);
        toRemove.push_back(index);  // Add the folder itself

        // Sort in reverse order so we can remove from back to front
        std::sort(toRemove.begin(), toRemove.end(), std::greater<int>());

        for (int idx : toRemove) {
            if (idx < 0 || idx >= static_cast<int>(entries.size())) continue;

            // Clear mapping for entries
            if (entries[idx].type == OSCEntry::ENTRY) {
                clearMapping(idx);
            }

            // Remove param handle
            if (paramHandles[idx]) {
                if (APP->engine) APP->engine->removeParamHandle(paramHandles[idx]);
                delete paramHandles[idx];
            }

            entries.erase(entries.begin() + idx);
            paramHandles.erase(paramHandles.begin() + idx);
        }

        // Rebuild lookup indexes
        rebuildPathToIndex();

        // Reset selected index
        selectedEntryIndex = -1;

        // Navigate to root if we were inside the deleted folder hierarchy
        if (needsNavigateToRoot) {
            currentFolderId = -1;
        }
    }

    // Delete all selected entries/folders
    void deleteSelectedEntries() {
        if (selectedEntries.empty()) return;

        // Collect all indices to remove, including folder contents
        std::set<int> toRemove;
        for (int idx : selectedEntries) {
            if (idx < 0 || idx >= static_cast<int>(entries.size())) continue;
            if (entries[idx].isFolder()) {
                // Collect folder contents recursively
                std::vector<int> contents;
                collectFolderContents(entries[idx].folderId, contents);
                for (int c : contents) toRemove.insert(c);
            }
            toRemove.insert(idx);
        }

        // Sort in reverse order to remove from back to front (preserves indices)
        std::vector<int> sortedRemove(toRemove.begin(), toRemove.end());
        std::sort(sortedRemove.begin(), sortedRemove.end(), std::greater<int>());

        // Check if current view folder is being deleted
        bool needsNavigateToRoot = false;
        for (int idx : sortedRemove) {
            if (entries[idx].isFolder()) {
                int fId = entries[idx].folderId;
                if (currentFolderId == fId || isFolderDescendant(currentFolderId, fId)) {
                    needsNavigateToRoot = true;
                }
            }
        }

        for (int idx : sortedRemove) {
            if (idx < 0 || idx >= static_cast<int>(entries.size())) continue;

            // Clear mapping for entries
            if (entries[idx].type == OSCEntry::ENTRY) {
                clearMapping(idx);
            }

            // Remove param handle
            if (paramHandles[idx]) {
                if (APP->engine) APP->engine->removeParamHandle(paramHandles[idx]);
                delete paramHandles[idx];
            }

            entries.erase(entries.begin() + idx);
            paramHandles.erase(paramHandles.begin() + idx);
        }

        rebuildPathToIndex();
        selectedEntries.clear();
        lastCheckboxClickIndex = -1;
        selectedEntryIndex = -1;

        if (needsNavigateToRoot) {
            currentFolderId = -1;
        }
    }

    // Copy selected entries' paths to clipboard
    void copySelectedEntries() {
        clipboard.clear();
        folderClipboard.clear();   // 項目コピー時はフォルダクリップボードをクリア
        clipboardSourceFolderId = currentFolderId;
        clipboardSourceLastIndex = -1;
        clipboardSourceAnchorPath.clear();
        for (int idx : selectedEntries) {  // std::set iterates ascending
            if (idx < 0 || idx >= static_cast<int>(entries.size())) continue;
            if (entries[idx].isFolder()) continue;  // Skip folders
            clipboard.push_back(entries[idx].path);
            clipboardSourceLastIndex = idx;  // Ends up as highest index
        }
        if (clipboardSourceLastIndex >= 0) {
            clipboardSourceAnchorPath = entries[clipboardSourceLastIndex].path;
        }
    }

    // Copy a single entry's path to clipboard
    void copySingleEntry(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;
        if (entries[index].isFolder()) return;
        clipboard.clear();
        folderClipboard.clear();   // 項目コピー時はフォルダクリップボードをクリア
        clipboard.push_back(entries[index].path);
        clipboardSourceFolderId = entries[index].parentFolderId;
        clipboardSourceLastIndex = index;
        clipboardSourceAnchorPath = entries[index].path;
    }

    // Paste clipboard entries into the current folder
    void pasteEntries() {
        if (clipboard.empty()) return;

        // Check if pasting in the same folder as the source
        bool sameFolder = (currentFolderId == clipboardSourceFolderId);
        int insertAfterIndex = -1;
        if (sameFolder && clipboardSourceLastIndex >= 0
            && clipboardSourceLastIndex < static_cast<int>(entries.size())
            && entries[clipboardSourceLastIndex].parentFolderId == clipboardSourceFolderId
            && entries[clipboardSourceLastIndex].path == clipboardSourceAnchorPath) {
            insertAfterIndex = clipboardSourceLastIndex;
        }

        // Add all entries (appended to end of vector)
        std::vector<int> newIndices;
        for (const auto& path : clipboard) {
            int idx = addEntry(path);
            newIndices.push_back(idx);
        }

        // If same folder with valid anchor, reorder new entries to sit after source
        if (insertAfterIndex >= 0 && !newIndices.empty()) {
            int numPasted = static_cast<int>(newIndices.size());
            int firstNewIdx = newIndices[0];
            for (int i = 0; i < numPasted; i++) {
                reorderEntry(firstNewIdx + i, insertAfterIndex + 1 + i);
            }
        }
    }

    // Paste clipboard entries into a specific folder
    void pasteEntriesIntoFolder(int folderId) {
        int savedFolderId = currentFolderId;
        currentFolderId = folderId;
        for (const auto& path : clipboard) {
            addEntry(path);
        }
        currentFolderId = savedFolderId;
    }

    // ── Whole-folder copy / paste (structure + paths only, unmapped) ──────────
    // Recursively collect a folder subtree into folderClipboard (parent before child).
    void collectFolderClip(int folderId, const std::string& name, int parentLocal, int& nextLocal) {
        int myLocal = nextLocal++;
        folderClipboard.push_back({true, name, myLocal, parentLocal});
        // direct child entries (non-folders)
        for (const auto& e : entries)
            if (!e.isFolder() && e.parentFolderId == folderId)
                folderClipboard.push_back({false, e.path, -1, myLocal});
        // child folders (recurse) — keeps parent-before-child ordering
        for (const auto& e : entries)
            if (e.isFolder() && e.parentFolderId == folderId)
                collectFolderClip(e.folderId, e.folderName, myLocal, nextLocal);
    }

    void copyFolder(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;
        if (!entries[index].isFolder()) return;
        folderClipboard.clear();
        clipboard.clear();                 // フォルダコピー時は項目クリップボードをクリア（混在回避）
        folderClipboardName = entries[index].folderName;
        int nextLocal = 0;
        collectFolderClip(entries[index].folderId, entries[index].folderName, -1, nextLocal);
    }

    // Recreate the copied folder subtree inside destFolderId (paths only, unmapped).
    void pasteFolderInto(int destFolderId) {
        if (folderClipboard.empty()) return;
        std::unordered_map<int,int> localToReal;     // localId -> new real folderId
        int savedFolderId = currentFolderId;
        for (const auto& node : folderClipboard) {
            if (node.isFolder) {
                int parentReal = (node.parentLocalId < 0) ? destFolderId
                                 : (localToReal.count(node.parentLocalId) ? localToReal[node.parentLocalId] : destFolderId);
                currentFolderId = parentReal;
                int idx = addFolder(node.text);
                localToReal[node.localId] = entries[idx].folderId;
            } else {
                int parentReal = localToReal.count(node.parentLocalId) ? localToReal[node.parentLocalId] : destFolderId;
                currentFolderId = parentReal;
                addEntry(node.text);          // 未マッピング・値0
            }
        }
        currentFolderId = savedFolderId;
    }

    // Collect all entry indices that are inside a folder (recursively)
    void collectFolderContents(int fId, std::vector<int>& result) {
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].parentFolderId == fId) {
                if (entries[i].isFolder()) {
                    // Recurse into subfolders
                    collectFolderContents(entries[i].folderId, result);
                }
                result.push_back(static_cast<int>(i));
            }
        }
    }

    // Get indices of entries/folders in a specific folder
    std::vector<int> getEntriesInFolder(int fId) {
        std::vector<int> result;
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].parentFolderId == fId) {
                result.push_back(static_cast<int>(i));
            }
        }
        return result;
    }

    // Count all entries (not folders) inside a folder recursively
    int getFolderItemCount(int fId) {
        int count = 0;
        for (const auto& entry : entries) {
            if (entry.parentFolderId == fId) {
                if (entry.isFolder()) {
                    count += getFolderItemCount(entry.folderId);
                } else {
                    count++;
                }
            }
        }
        return count;
    }

    // Get breadcrumb path from root to current folder
    // Returns vector of {folderId, folderName} pairs
    std::vector<std::pair<int, std::string>> getBreadcrumbPath() {
        std::vector<std::pair<int, std::string>> path;

        int fId = currentFolderId;
        while (fId >= 0) {
            // Find the folder entry with this folderId
            bool found = false;
            for (const auto& entry : entries) {
                if (entry.isFolder() && entry.folderId == fId) {
                    path.push_back({fId, entry.folderName});
                    fId = entry.parentFolderId;
                    found = true;
                    break;
                }
            }
            if (!found) break;  // Safety: folder not found
        }

        // Reverse so it goes from root to current
        std::reverse(path.begin(), path.end());
        return path;
    }

    // Navigate into a folder
    void navigateToFolder(int fId) {
        currentFolderId = fId;
    }

    // Navigate up one level
    void navigateUp() {
        if (currentFolderId < 0) return;  // Already at root

        // Find parent of current folder
        for (const auto& entry : entries) {
            if (entry.isFolder() && entry.folderId == currentFolderId) {
                currentFolderId = entry.parentFolderId;
                return;
            }
        }
        // Fallback: go to root
        currentFolderId = -1;
    }

    // Check if candidateId is a descendant of ancestorId
    bool isFolderDescendant(int candidateId, int ancestorId) {
        if (candidateId < 0 || ancestorId < 0) return false;

        int fId = candidateId;
        while (fId >= 0) {
            if (fId == ancestorId) return true;
            // Find parent
            bool found = false;
            for (const auto& entry : entries) {
                if (entry.isFolder() && entry.folderId == fId) {
                    fId = entry.parentFolderId;
                    found = true;
                    break;
                }
            }
            if (!found) break;
        }
        return false;
    }

    // Move an entry/folder to a different folder
    void moveToFolder(int entryIndex, int targetFolderId) {
        if (entryIndex < 0 || entryIndex >= static_cast<int>(entries.size())) return;

        // Prevent moving a folder into itself or its descendants
        if (entries[entryIndex].isFolder()) {
            if (entries[entryIndex].folderId == targetFolderId) return;
            if (isFolderDescendant(targetFolderId, entries[entryIndex].folderId)) return;
        }

        entries[entryIndex].parentFolderId = targetFolderId;
    }

    // Rename a folder
    void renameFolder(int entryIndex, const std::string& newName) {
        if (entryIndex < 0 || entryIndex >= static_cast<int>(entries.size())) return;
        if (!entries[entryIndex].isFolder()) return;
        entries[entryIndex].folderName = newName;
    }

    // Get all folders (for "move to" menus)
    // Build the full path string for a folder (e.g. "/ Parent / Child")
    std::string getFolderPath(int folderId) {
        std::vector<std::string> parts;
        int fId = folderId;
        while (fId >= 0) {
            bool found = false;
            for (const auto& e : entries) {
                if (e.isFolder() && e.folderId == fId) {
                    parts.push_back(e.folderName);
                    fId = e.parentFolderId;
                    found = true;
                    break;
                }
            }
            if (!found) break;
        }
        std::reverse(parts.begin(), parts.end());
        std::string path = "/";
        for (size_t i = 0; i < parts.size(); i++) {
            if (i > 0) path += " / ";
            else path += " ";
            path += parts[i];
        }
        return path;
    }

    std::vector<std::pair<int, std::string>> getAllFolders() {
        std::vector<std::pair<int, std::string>> result;
        for (const auto& entry : entries) {
            if (entry.isFolder()) {
                result.push_back({entry.folderId, getFolderPath(entry.folderId)});
            }
        }
        return result;
    }

    //-------------------------------------------------------------------------
    // Mapping
    //-------------------------------------------------------------------------

    void setMapping(int index, int64_t moduleId, int paramId) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;
        if (entries[index].isFolder()) return;  // Folders can't be mapped

        entries[index].targetModuleId = moduleId;
        entries[index].targetParamId = paramId;

        // Update param handle and set indicator color (cyan for OSC)
        if (paramHandles[index] && APP->engine) {
            APP->engine->updateParamHandle(paramHandles[index], moduleId, paramId, true);
            paramHandles[index]->color = ML_CRYSTAL();  // crystal indicator for OSC
        }
    }

    void clearMapping(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;
        if (entries[index].isFolder()) return;  // Folders don't have mappings

        entries[index].targetModuleId = -1;
        entries[index].targetParamId = -1;

        // Clear param handle (may be nullptr for folders)
        if (paramHandles[index] && APP->engine) {
            APP->engine->updateParamHandle(paramHandles[index], -1, 0, true);
        }
    }

    void enableMappingMode() {
        mappingMode = true;
        selectedEntryIndex = -1;
    }

    void disableMappingMode() {
        mappingMode = false;
        selectedEntryIndex = -1;
    }

    // Called when user clicks a parameter while in mapping mode
    void onParamClicked(int64_t moduleId, int paramId) {
        if (!mappingMode || selectedEntryIndex < 0) return;

        setMapping(selectedEntryIndex, moduleId, paramId);

        // Keep entry selected so user can re-map by clicking another parameter
        // Entry will be deselected when user clicks a different entry or disables mapping mode
    }

    // Get parameter name for display (includes module name and ID for uniqueness)
    std::string getParamName(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return "";

        const auto& entry = entries[index];
        if (!entry.isMapped()) return "";

        Module* targetModule = APP->engine->getModule(entry.targetModuleId);
        if (!targetModule) return "";

        if (entry.targetParamId < 0 ||
            entry.targetParamId >= static_cast<int>(targetModule->paramQuantities.size())) {
            return "";
        }

        ParamQuantity* pq = targetModule->paramQuantities[entry.targetParamId];
        if (!pq) return "";

        // Get module name
        std::string moduleName = "Module";
        if (targetModule->model) {
            moduleName = targetModule->model->name;
            if (moduleName.empty()) {
                moduleName = targetModule->model->slug;
            }
        }

        // Format: "ModuleName: ParamLabel"
        char buf[256];
        snprintf(buf, sizeof(buf), "%s: %s",
                 moduleName.c_str(),
                 pq->getLabel().c_str());
        return std::string(buf);
    }

    //-------------------------------------------------------------------------
    // Select All
    //-------------------------------------------------------------------------

    // Helper function for case-insensitive search
    static std::string toLowerStr(const std::string& s) {
        std::string out = s;
        for (auto& c : out) c = std::tolower(static_cast<unsigned char>(c));
        return out;
    }

    void selectAllVisibleEntries() {
        selectedEntries.clear();

        if (searchFilter.empty()) {
            // Select all entries in current folder
            for (size_t i = 0; i < entries.size(); i++) {
                if (entries[i].parentFolderId == currentFolderId) {
                    selectedEntries.insert(static_cast<int>(i));
                }
            }
        } else {
            // Select all matching entries (same logic as search display)
            std::string filterLower = toLowerStr(searchFilter);
            for (size_t i = 0; i < entries.size(); i++) {
                if (entries[i].isFolder()) {
                    if (toLowerStr(entries[i].folderName).find(filterLower) != std::string::npos) {
                        selectedEntries.insert(static_cast<int>(i));
                    }
                    continue;
                }
                bool matchesPath = toLowerStr(entries[i].path).find(filterLower) != std::string::npos;
                std::string paramName = getParamName(static_cast<int>(i));
                bool matchesParam = !paramName.empty() && toLowerStr(paramName).find(filterLower) != std::string::npos;

                if (matchesPath || matchesParam) {
                    selectedEntries.insert(static_cast<int>(i));
                }
            }
        }
    }

    //-------------------------------------------------------------------------
    // Undo/Redo
    //-------------------------------------------------------------------------

    UndoSnapshot captureSnapshot() {
        UndoSnapshot snap;
        snap.currentFolderId = currentFolderId;
        snap.nextFolderUniqueId = nextFolderUniqueId;
        snap.entries.reserve(entries.size());
        for (const auto& e : entries) {
            UndoSnapshot::EntrySnapshot es;
            es.type = e.type;
            es.path = e.path;
            es.value = e.value;
            es.targetModuleId = e.targetModuleId;
            es.targetParamId = e.targetParamId;
            es.parentFolderId = e.parentFolderId;
            es.folderId = e.folderId;
            es.folderName = e.folderName;
            snap.entries.push_back(std::move(es));
        }
        return snap;
    }

    void restoreSnapshot(const UndoSnapshot& snap) {
        // Remove all existing param handles from engine
        for (auto* handle : paramHandles) {
            if (handle) {
                if (APP->engine) APP->engine->removeParamHandle(handle);
                delete handle;
            }
        }
        paramHandles.clear();
        entries.clear();
        pathToIndex.clear();

        // Restore structural state
        currentFolderId = snap.currentFolderId;
        nextFolderUniqueId = snap.nextFolderUniqueId;

        // Reconstruct entries and param handles
        for (const auto& es : snap.entries) {
            OSCEntry entry;
            entry.type = es.type;
            entry.path = es.path;
            entry.value = es.value;
            entry.targetModuleId = es.targetModuleId;
            entry.targetParamId = es.targetParamId;
            entry.parentFolderId = es.parentFolderId;
            entry.folderId = es.folderId;
            entry.folderName = es.folderName;

            entries.push_back(entry);

            if (es.type == OSCEntry::FOLDER) {
                paramHandles.push_back(nullptr);
            } else {
                ParamHandle* handle = new ParamHandle();
                handle->color = ML_CRYSTAL();  // crystal indicator for OSC
                if (APP->engine) APP->engine->addParamHandle(handle);
                paramHandles.push_back(handle);

                // Restore mapping if was mapped
                if (es.targetModuleId >= 0 && APP->engine) {
                    APP->engine->updateParamHandle(handle, es.targetModuleId, es.targetParamId, true);
                }
            }
        }

        // Rebuild lookup indexes
        rebuildPathToIndex();

        // Reset transient selection state
        selectedEntryIndex = -1;
        selectedEntries.clear();
        lastCheckboxClickIndex = -1;
    }

    void pushUndoSnapshot() {
        undoStack.push_back(captureSnapshot());
        if (static_cast<int>(undoStack.size()) > MAX_UNDO_STEPS) {
            undoStack.pop_front();
        }
        redoStack.clear();  // New action invalidates redo history
    }

    void undo() {
        if (undoStack.empty()) return;

        // Push current state onto redo stack (no limit)
        redoStack.push_back(captureSnapshot());

        // Pop and restore from undo stack
        UndoSnapshot snap = std::move(undoStack.back());
        undoStack.pop_back();
        restoreSnapshot(snap);
    }

    void redo() {
        if (redoStack.empty()) return;

        // Push current state onto undo stack
        undoStack.push_back(captureSnapshot());
        if (static_cast<int>(undoStack.size()) > MAX_UNDO_STEPS) {
            undoStack.pop_front();
        }

        // Pop and restore from redo stack
        UndoSnapshot snap = std::move(redoStack.back());
        redoStack.pop_back();
        restoreSnapshot(snap);
    }

    bool canUndo() const { return !undoStack.empty(); }
    bool canRedo() const { return !redoStack.empty(); }

    //-------------------------------------------------------------------------
    // Export/Load Configuration
    //-------------------------------------------------------------------------

    void exportConfig(const char* filepath) {
        json_t* rootJ = json_object();

        json_object_set_new(rootJ, "version", json_integer(2));
        json_object_set_new(rootJ, "ipAddress", json_string(ipAddress.c_str()));
        json_object_set_new(rootJ, "port", json_string(port.c_str()));
        json_object_set_new(rootJ, "nextFolderUniqueId", json_integer(nextFolderUniqueId));

        json_t* entriesJ = json_array();
        for (const auto& entry : entries) {
            json_t* entryJ = json_object();
            if (entry.isFolder()) {
                json_object_set_new(entryJ, "type", json_string("folder"));
                json_object_set_new(entryJ, "folderId", json_integer(entry.folderId));
                json_object_set_new(entryJ, "folderName", json_string(entry.folderName.c_str()));
            } else {
                json_object_set_new(entryJ, "type", json_string("entry"));
                json_object_set_new(entryJ, "path", json_string(entry.path.c_str()));
                json_object_set_new(entryJ, "value", json_real(entry.value));
                json_object_set_new(entryJ, "targetModuleId", json_integer(entry.targetModuleId));
                json_object_set_new(entryJ, "targetParamId", json_integer(entry.targetParamId));
            }
            json_object_set_new(entryJ, "parentFolderId", json_integer(entry.parentFolderId));
            json_array_append_new(entriesJ, entryJ);
        }
        json_object_set_new(rootJ, "entries", entriesJ);

        FILE* file = std::fopen(filepath, "w");
        if (file) {
            json_dumpf(rootJ, file, JSON_INDENT(2));
            std::fclose(file);
        }

        json_decref(rootJ);
    }

    void loadConfig(const char* filepath) {
        FILE* file = std::fopen(filepath, "r");
        if (!file) return;

        json_error_t error;
        json_t* rootJ = json_loadf(file, 0, &error);
        std::fclose(file);

        if (!rootJ) return;

        // Clear existing entries
        clearAllEntries();

        // Load IP and port
        json_t* ipJ = json_object_get(rootJ, "ipAddress");
        if (ipJ && json_is_string(ipJ)) {
            ipAddress = json_string_value(ipJ);
        }

        json_t* portJ = json_object_get(rootJ, "port");
        if (portJ && json_is_string(portJ)) {
            port = json_string_value(portJ);
        }

        // Check version
        int version = 1;
        json_t* versionJ = json_object_get(rootJ, "version");
        if (versionJ) version = static_cast<int>(json_integer_value(versionJ));

        if (version >= 2) {
            json_t* nfJ = json_object_get(rootJ, "nextFolderUniqueId");
            if (nfJ) nextFolderUniqueId = static_cast<int>(json_integer_value(nfJ));
        }

        // Load entries with full data
        json_t* entriesJ = json_object_get(rootJ, "entries");
        if (entriesJ && json_is_array(entriesJ)) {
            size_t i;
            json_t* entryJ;
            json_array_foreach(entriesJ, i, entryJ) {
                // Handle old format (string)
                if (json_is_string(entryJ)) {
                    addEntry(json_string_value(entryJ));
                    continue;
                }

                if (!json_is_object(entryJ)) continue;

                // Check entry type
                json_t* typeJ = json_object_get(entryJ, "type");
                std::string entryType = typeJ ? json_string_value(typeJ) : "entry";

                int parentFolderId = -1;
                json_t* pfJ = json_object_get(entryJ, "parentFolderId");
                if (pfJ) parentFolderId = static_cast<int>(json_integer_value(pfJ));

                if (entryType == "folder") {
                    // Restore folder
                    json_t* fnJ = json_object_get(entryJ, "folderName");
                    json_t* fiJ = json_object_get(entryJ, "folderId");
                    if (fnJ && fiJ) {
                        OSCEntry entry;
                        entry.type = OSCEntry::FOLDER;
                        entry.folderName = json_string_value(fnJ);
                        entry.folderId = static_cast<int>(json_integer_value(fiJ));
                        entry.parentFolderId = parentFolderId;

                        entries.push_back(entry);
                        paramHandles.push_back(nullptr);
                    }
                } else if (entryType == "keymap") {
                    // Skip legacy key mapping entries
                    continue;
                } else {
                    // Restore OSC entry
                    json_t* pathJ = json_object_get(entryJ, "path");
                    if (!pathJ || !json_is_string(pathJ)) continue;

                    int savedFolderId = currentFolderId;
                    currentFolderId = parentFolderId;
                    int index = addEntry(json_string_value(pathJ));
                    currentFolderId = savedFolderId;
                    entries[index].parentFolderId = parentFolderId;

                    // Restore value
                    json_t* valueJ = json_object_get(entryJ, "value");
                    if (valueJ && json_is_real(valueJ)) {
                        entries[index].value = static_cast<float>(json_real_value(valueJ));
                    }

                    // Restore mapping
                    int64_t moduleId = json_integer_value(json_object_get(entryJ, "targetModuleId"));
                    int paramId = static_cast<int>(json_integer_value(json_object_get(entryJ, "targetParamId")));

                    if (moduleId >= 0) {
                        setMapping(index, moduleId, paramId);
                    }
                }
            }
        }

        json_decref(rootJ);

        // Navigate to root after loading
        currentFolderId = -1;
    }

    //-------------------------------------------------------------------------
    // Processing
    //-------------------------------------------------------------------------

    // 空実装: OSC受信処理は pumpOSC() で行い、OSCMapWidget::step()（UIスレッド）
    // から駆動する。オーディオデバイス未駆動などでエンジンがアイドルだと process()
    // は回らず、受信・LED・マッピング適用が全て止まるため、ここには何も置かない。
    void process(const ProcessArgs& args) override { (void)args; }

    // OSC受信パイプライン（UIスレッド step() から毎フレーム呼ぶ）:
    //   ヘルスチェック → キュー drain → Monitor 記録 → マッピング適用 →
    //   LED 更新 → アクティビティフラグ消去。
    // 全て UI スレッドで完結するので entries への並行アクセス競合も無い。
    void pumpOSC() {
        // 受信スレッドが落ちていたら ~0.5秒間隔で再起動
        if (receiving && !oscReceiver.isRunning() && (uiFrame % 30 == 0)) {
            receiving = false;
            startReceiver();
        }

        // Drain OSC message queue
        OSCMessage msg;
        while (oscReceiver.shift(&msg)) {
            // Always log to monitor (rolling buffer of last 50 messages)
            {
                MonitorEntry me;
                me.address = msg.getAddress();
                // Format arguments
                std::string argStr;
                for (size_t a = 0; a < msg.getNumArgs(); a++) {
                    if (a > 0) argStr += ", ";
                    char tag = msg.getArgType(a);
                    if (tag == 'f') {
                        char buf[32];
                        snprintf(buf, sizeof(buf), "%.4f", msg.getArgAsFloat(a));
                        argStr += buf;
                    } else if (tag == 'i') {
                        argStr += std::to_string(msg.getArgAsInt(a));
                    } else if (tag == 's') {
                        argStr += "\"" + msg.getArgAsString(a) + "\"";
                    } else {
                        argStr += "?";
                    }
                }
                me.args = argStr;
                // Capture first float arg for slider visualization
                for (size_t a = 0; a < msg.getNumArgs(); a++) {
                    if (msg.getArgType(a) == 'f') {
                        me.hasFloat = true;
                        me.firstFloatValue = clamp(msg.getArgAsFloat(a), 0.f, 1.f);
                        break;
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(monitorMutex);
                    monitorLog.push_back(me);
                    if (static_cast<int>(monitorLog.size()) > MONITOR_MAX_ENTRIES) {
                        monitorLog.erase(monitorLog.begin());
                    }
                }
            }
            processOSCMessage(msg, uiFrame);
        }

        // マッピング適用（applyMapping 内で isDirty 判定するので毎フレームでも軽い）
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].isMapped()) {
                applyMapping(static_cast<int>(i));
            }
        }

        // パラメータ -> OSC フィードバック（VCV 側で値が変わったら KARENO へ返す）。
        // applyMapping と同じ UI スレッドなのでパラメータ読取は安全。変化したものだけ送る。
        for (size_t i = 0; i < entries.size(); i++) {
            auto& fe = entries[i];
            if (!fe.isMapped()) continue;
            Module* tm = APP->engine->getModule(fe.targetModuleId);
            if (!tm) continue;
            if (fe.targetParamId < 0 ||
                fe.targetParamId >= static_cast<int>(tm->paramQuantities.size())) continue;
            ParamQuantity* pq = tm->paramQuantities[fe.targetParamId];
            if (!pq) continue;
            float cur = clamp(pq->getScaledValue(), 0.f, 1.f);
            if (fe.lastFeedbackValue < 0.f || std::fabs(cur - fe.lastFeedbackValue) > 1e-3f) {
                fe.lastFeedbackValue = cur;
                sendFeedback(fe.path, cur);
            }
        }

        // LED 更新（実ソケット状態を反映）
        lights[LIGHT_RECV].setBrightness((receiving && oscReceiver.isRunning()) ? 1.0f : 0.0f);
        lights[LIGHT_MAPPING].setBrightness(mappingMode ? 1.0f : 0.0f);

        // アクティビティフラグ消去（step ~60fps 基準で約15フレーム ≈ 0.25秒）
        uiFrame++;
        for (auto& entry : entries) {
            if (entry.isActive && (uiFrame - entry.lastUpdateFrame > 15)) {
                entry.isActive = false;
            }
        }

        // CV エクスパンダー用スナップショットを更新（UIスレッド）。CV台が cvSource() で直接読む。
        fillCVSnapshot();
    }

    void processOSCMessage(const OSCMessage& msg, uint64_t frame) {
        // Find all entries matching this path
        auto indices = findEntriesByPath(msg.getAddress());
        if (indices.empty()) {
            // Path not found - ignore (no auto-learn)
            return;
        }

        // Get first numeric argument as value
        float value = 0.0f;
        if (msg.getNumArgs() > 0) {
            value = msg.getArgAsFloat(0);
        }

        // Clamp to 0-1 range (assumes normalized OSC values)
        value = clamp(value, 0.0f, 1.0f);

        // Update ALL entries with this path (one OSC message can drive multiple parameters)
        for (size_t index : indices) {
            // 受信値は entry.value と同じでも必ず適用する。パッチロードや VCV パネル操作で
            // 実パラメータだけが動くと entry.value と食い違い、「同値だから適用しない」だと
            // KARENO からの OFF(0.0) が捨てられて VCV 側が ON のまま戻ってしまう
            // （TYCHE T/X deja vu ボタンが押してもすぐ点き直すバグの原因）。
            entries[index].value = value;
            entries[index].isDirty = true;
            entries[index].lastUpdateFrame = frame;
            entries[index].isActive = true;
        }
    }

    // パラメータ -> OSC フィードバック送信。同梱 oscpack は送信シリアライザ非搭載のため、
    // "/path" + float1個 の OSC メッセージを手書きエンコードして UdpSocket で直接送る。
    // 失敗してもモジュールは止めない（try/catch で握りつぶす）。
    void sendFeedback(const std::string& path, float value) {
        if (!feedbackSocket) {
            try {
                feedbackSocket = new UdpSocket();
                feedbackSocket->Connect(IpEndpointName("127.0.0.1", FEEDBACK_PORT));
            } catch (...) {
                if (feedbackSocket) { delete feedbackSocket; feedbackSocket = nullptr; }
                return;
            }
        }
        char buf[512];
        size_t apad = (path.size() + 1 + 3) & ~size_t(3);   // address + null, pad to 4 bytes
        if (apad + 8 > sizeof(buf)) return;                  // path too long -> skip
        std::memset(buf, 0, apad + 8);
        std::memcpy(buf, path.c_str(), path.size());
        size_t pos = apad;
        buf[pos] = ','; buf[pos + 1] = 'f';                  // typetag ",f" (rest already 0-padded)
        pos += 4;
        uint32_t bits; std::memcpy(&bits, &value, 4);        // float -> big-endian (network order)
        buf[pos + 0] = char((bits >> 24) & 0xff);
        buf[pos + 1] = char((bits >> 16) & 0xff);
        buf[pos + 2] = char((bits >> 8) & 0xff);
        buf[pos + 3] = char(bits & 0xff);
        pos += 4;
        try { feedbackSocket->Send(buf, pos); } catch (...) { /* non-fatal */ }
    }

    void applyMapping(int index) {
        if (index < 0 || index >= static_cast<int>(entries.size())) return;

        auto& entry = entries[index];
        if (!entry.isMapped()) return;
        if (!entry.isDirty) return;  // Skip if value hasn't changed

        // Get target module
        Module* targetModule = APP->engine->getModule(entry.targetModuleId);
        if (!targetModule) {
            // Module was deleted - mark for deferred cleanup
            // DON'T call clearMapping() here - we're on the audio thread!
            entry.needsCleanup = true;
            entry.isDirty = false;
            return;
        }

        // Get parameter
        if (entry.targetParamId < 0 ||
            entry.targetParamId >= static_cast<int>(targetModule->paramQuantities.size())) {
            entry.needsCleanup = true;
            entry.isDirty = false;
            return;
        }

        ParamQuantity* pq = targetModule->paramQuantities[entry.targetParamId];
        if (!pq) {
            entry.needsCleanup = true;
            entry.isDirty = false;
            return;
        }

        // Check if this is a switch/button type parameter
        SwitchQuantity* sq = dynamic_cast<SwitchQuantity*>(pq);
        if (sq) {
            // For buttons/switches: use the switch's actual min/max values
            // OSC value >= 0.5 = maxValue (ON), < 0.5 = minValue (OFF)
            // This respects buttons that may have inverted value ranges
            pq->setValue(entry.value >= 0.5f ? sq->maxValue : sq->minValue);
        } else {
            // Apply value (scaled to parameter range)
            pq->setScaledValue(entry.value);
        }

        // Echo suppression: record what we just pushed so the feedback pass
        // below does not bounce KARENO's own value straight back to it.
        entry.lastFeedbackValue = clamp(pq->getScaledValue(), 0.f, 1.f);
        entry.isDirty = false;  // Clear dirty flag after applying

        // 適用ACK: 「このパスは本当にパラメータへ届いた」を KARENO へ返す（2026-08-12）。
        // MELOMAP は未登録パスを黙って捨てるので、KARENO 側は送っただけでは成否が分からない
        // （ZCV のマッピングがパッチに無く、原因不明のまま連携が切れていた事故の恒久対策）。
        // ここは「マップ済み・モジュール実在・パラメータ実在」を全て通過した後なので、
        // ACK が来ない = どこかが欠けている、と断定できる。
        // 送りすぎ防止に 1 パス 2 秒間隔（KARENO は1回受け取れば警告を消す）。
        {
            double nowMs = rack::system::getTime() * 1000.0;
            if (entry.lastAckMs < 0.0 || nowMs - entry.lastAckMs > 2000.0) {
                entry.lastAckMs = nowMs;
                ackTx.send1(("/mmack" + entry.path).c_str(), 1.f);
            }
        }
    }

    //-------------------------------------------------------------------------
    // Serialization
    //-------------------------------------------------------------------------

    json_t* dataToJson() override {
        json_t* rootJ = json_object();

        // Version 2 format with folder support
        json_object_set_new(rootJ, "version", json_integer(2));

        // Settings
        json_object_set_new(rootJ, "ipAddress", json_string(ipAddress.c_str()));
        json_object_set_new(rootJ, "port", json_string(port.c_str()));
        json_object_set_new(rootJ, "receiving", json_boolean(receiving));

        // Folder state
        json_object_set_new(rootJ, "currentFolderId", json_integer(currentFolderId));
        json_object_set_new(rootJ, "nextFolderUniqueId", json_integer(nextFolderUniqueId));

        // Entries (entries and folders)
        json_t* entriesJ = json_array();
        for (const auto& entry : entries) {
            json_t* entryJ = json_object();
            if (entry.isFolder()) {
                json_object_set_new(entryJ, "type", json_string("folder"));
                json_object_set_new(entryJ, "folderId", json_integer(entry.folderId));
                json_object_set_new(entryJ, "folderName", json_string(entry.folderName.c_str()));
            } else {
                json_object_set_new(entryJ, "type", json_string("entry"));
                json_object_set_new(entryJ, "path", json_string(entry.path.c_str()));
                json_object_set_new(entryJ, "targetModuleId", json_integer(entry.targetModuleId));
                json_object_set_new(entryJ, "targetParamId", json_integer(entry.targetParamId));
            }
            json_object_set_new(entryJ, "parentFolderId", json_integer(entry.parentFolderId));
            json_array_append_new(entriesJ, entryJ);
        }
        json_object_set_new(rootJ, "entries", entriesJ);

        return rootJ;
    }

    void dataFromJson(json_t* rootJ) override {
        // Clear existing
        clearAllEntries();

        // Settings
        json_t* ipJ = json_object_get(rootJ, "ipAddress");
        if (ipJ) ipAddress = json_string_value(ipJ);

        json_t* portJ = json_object_get(rootJ, "port");
        if (portJ) port = json_string_value(portJ);

        // Check version
        int version = 1;
        json_t* versionJ = json_object_get(rootJ, "version");
        if (versionJ) version = static_cast<int>(json_integer_value(versionJ));

        if (version >= 2) {
            // Restore folder state
            json_t* cfJ = json_object_get(rootJ, "currentFolderId");
            if (cfJ) currentFolderId = static_cast<int>(json_integer_value(cfJ));

            json_t* nfJ = json_object_get(rootJ, "nextFolderUniqueId");
            if (nfJ) nextFolderUniqueId = static_cast<int>(json_integer_value(nfJ));
        }

        // Entries
        json_t* entriesJ = json_object_get(rootJ, "entries");
        if (entriesJ) {
            size_t i;
            json_t* entryJ;
            json_array_foreach(entriesJ, i, entryJ) {
                // Check entry type
                json_t* typeJ = json_object_get(entryJ, "type");
                std::string entryType = typeJ ? json_string_value(typeJ) : "entry";

                int parentFolderId = -1;
                json_t* pfJ = json_object_get(entryJ, "parentFolderId");
                if (pfJ) parentFolderId = static_cast<int>(json_integer_value(pfJ));

                if (entryType == "folder") {
                    // Restore folder
                    json_t* fnJ = json_object_get(entryJ, "folderName");
                    json_t* fiJ = json_object_get(entryJ, "folderId");
                    if (fnJ && fiJ) {
                        OSCEntry entry;
                        entry.type = OSCEntry::FOLDER;
                        entry.folderName = json_string_value(fnJ);
                        entry.folderId = static_cast<int>(json_integer_value(fiJ));
                        entry.parentFolderId = parentFolderId;

                        entries.push_back(entry);
                        paramHandles.push_back(nullptr);  // Folders don't have param handles
                    }
                } else if (entryType == "keymap") {
                    // Skip legacy key mapping entries
                    continue;
                } else {
                    // Restore OSC entry
                    json_t* pathJ = json_object_get(entryJ, "path");
                    if (!pathJ) continue;

                    std::string path = json_string_value(pathJ);

                    // Temporarily set currentFolderId to place entry in correct folder
                    int savedFolderId = currentFolderId;
                    currentFolderId = parentFolderId;
                    int index = addEntry(path);
                    currentFolderId = savedFolderId;

                    // Override parentFolderId (addEntry sets it from currentFolderId)
                    entries[index].parentFolderId = parentFolderId;

                    int64_t moduleId = json_integer_value(json_object_get(entryJ, "targetModuleId"));
                    int paramId = static_cast<int>(json_integer_value(json_object_get(entryJ, "targetParamId")));

                    if (moduleId >= 0) {
                        setMapping(index, moduleId, paramId);
                    }
                }
            }
        }

        // 受信は process() に遅延起動させる（常時自動接続）。
        // ここで start/stop すると oscpack の Run() 前に AsynchronousBreak が消え、
        // join が永久ハング → 起動/Cmd+Q で固まる（2026-06-22 クラッシュログ参照）。
        // dataFromJson が ip/port をセット済みなので、process() で読み込んだポートに張られる。
        receiverStartPending = true;

        // Clear undo/redo stacks on session load
        undoStack.clear();
        redoStack.clear();
    }
};

//-----------------------------------------------------------------------------
// UI Components
//-----------------------------------------------------------------------------

// Text field for IP/Port/Search
struct OSCMapTextField : LedDisplayTextField {
    OSCMapModule* module = nullptr;
    std::string* target = nullptr;
    std::function<void()> onChange = nullptr;

    void step() override {
        LedDisplayTextField::step();
        // Check if this widget is selected (focused)
        bool focused = (APP->event->getSelectedWidget() == this);
        if (module && target && !focused) {
            // Sync display with module data
            if (text != *target) {
                text = *target;
            }
        }
    }

    void draw(const DrawArgs& args) override {
        LedDisplayTextField::draw(args);

        // Draw placeholder if empty and not focused
        if (text.empty() && !placeholder.empty()) {
            bool focused = (APP->event->getSelectedWidget() == this);
            if (!focused) {
                NVGcontext* vg = args.vg;
                nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x55));  // crystal dim placeholder
                nvgFontSize(vg, 12);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                nvgText(vg, textOffset.x, box.size.y / 2, placeholder.c_str(), nullptr);
            }
        }
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        nvgScissor(args.vg, RECT_ARGS(args.clipBox));
        if (layer == 1) {
            NVGcontext* vg = args.vg;
            std::shared_ptr<window::Font> font = APP->window->loadFont(fontPath);
            if (font && font->handle >= 0) {
                nvgFontFaceId(vg, font->handle);
                nvgFontSize(vg, 12);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                float textY = box.size.y / 2;

                bool focused = (this == APP->event->getSelectedWidget());

                // Selection highlight
                if (focused && cursor != selection && !text.empty()) {
                    int selStart = std::min(cursor, selection);
                    int selEnd = std::max(cursor, selection);
                    float startX = textOffset.x;
                    float endX = textOffset.x;
                    if (selStart > 0) {
                        float bounds[4];
                        nvgTextBounds(vg, 0, 0, text.substr(0, selStart).c_str(), NULL, bounds);
                        startX = textOffset.x + (bounds[2] - bounds[0]);
                    }
                    {
                        float bounds[4];
                        nvgTextBounds(vg, 0, 0, text.substr(0, selEnd).c_str(), NULL, bounds);
                        endX = textOffset.x + (bounds[2] - bounds[0]);
                    }
                    nvgBeginPath(vg);
                    nvgRect(vg, startX, 3, endX - startX, box.size.y - 6);
                    NVGcolor selColor = color;
                    selColor.a = 0.5;
                    nvgFillColor(vg, selColor);
                    nvgFill(vg);
                }

                // Text (発光: グロー3パス outer→inner→sharp)
                nvgSave(vg);
                nvgScissor(vg, textOffset.x, 0, box.size.x - 2 * textOffset.x, box.size.y);
                {
                    NVGcolor g1 = color; g1.a *= 0.38f;
                    NVGcolor g2 = color; g2.a *= 0.67f;
                    nvgFontBlur(vg, 8.f); nvgFillColor(vg, g1); nvgText(vg, textOffset.x, textY, text.c_str(), NULL);
                    nvgFontBlur(vg, 3.f); nvgFillColor(vg, g2); nvgText(vg, textOffset.x, textY, text.c_str(), NULL);
                    nvgFontBlur(vg, 0.f); nvgFillColor(vg, color); nvgText(vg, textOffset.x, textY, text.c_str(), NULL);
                }
                nvgRestore(vg);

                // Cursor (solid, same color as text)
                if (focused && cursor == selection) {
                    float cursorX = textOffset.x;
                    if (cursor > 0 && cursor <= (int)text.size()) {
                        float bounds[4];
                        nvgTextBounds(vg, 0, 0, text.substr(0, cursor).c_str(), NULL, bounds);
                        cursorX = textOffset.x + (bounds[2] - bounds[0]);
                    }
                    nvgBeginPath(vg);
                    nvgRect(vg, cursorX, 4, 1, box.size.y - 8);
                    nvgFillColor(vg, color);
                    nvgFill(vg);
                }
            }
        }
        Widget::drawLayer(args, layer);
        nvgResetScissor(args.vg);
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS && e.key == GLFW_KEY_ENTER) {
            // Apply on Enter
            if (target) {
                *target = text;
            }
            if (onChange) {
                onChange();
            }
            e.consume(this);
            APP->event->setSelectedWidget(nullptr);
            return;
        }
        LedDisplayTextField::onSelectKey(e);
        // Update target after backspace/delete for live search
        if (e.action == GLFW_PRESS && (e.key == GLFW_KEY_BACKSPACE || e.key == GLFW_KEY_DELETE)) {
            if (target) {
                *target = text;
            }
            if (onChange) {
                onChange();
            }
        }
    }

    void onSelectText(const SelectTextEvent& e) override {
        LedDisplayTextField::onSelectText(e);
        // Update target on every text change for live search
        if (target) {
            *target = text;
        }
        if (onChange) {
            onChange();
        }
    }

    void onDeselect(const DeselectEvent& e) override {
        // Apply on deselect
        if (target) {
            *target = text;
        }
        if (onChange) {
            onChange();
        }
        LedDisplayTextField::onDeselect(e);
    }
};

// Custom TextField that propagates Enter/Escape to callbacks (for dialogs) - Cyberpunk themed
struct DialogTextField : ui::TextField {
    std::function<void()> onEnter = nullptr;
    std::function<void()> onEscape = nullptr;
    float textScrollOffset = 0.f;  // Horizontal scroll offset for long text

    void draw(const DrawArgs& args) override {
        // Don't draw on layer 0 - all rendering happens on layer 1
        // Still call Widget::draw to propagate to children if any
        Widget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Dark background
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x0a, 0x0a, 0x10));
            nvgFill(vg);

            // Crystal outline
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            // Setup font for measurements
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

            float margin = 5.f;
            float visibleWidth = box.size.x - margin * 2;

            bool focused = (APP->event->getSelectedWidget() == this);

            // Display placeholder when text is empty
            if (text.empty() && !placeholder.empty()) {
                nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x70));  // Crystal dim placeholder
                nvgText(vg, margin, box.size.y / 2, placeholder.c_str(), nullptr);
            }

            {
                // Calculate cursor pixel position (unscrolled, relative to text start)
                float cursorPixelX = 0.f;
                if (cursor > 0 && cursor <= (int)text.size()) {
                    float bounds[4];
                    nvgTextBounds(vg, 0, 0, text.substr(0, cursor).c_str(), nullptr, bounds);
                    cursorPixelX = bounds[2] - bounds[0];
                }

                // Auto-scroll to keep cursor visible within the text box
                if (cursorPixelX - textScrollOffset > visibleWidth) {
                    textScrollOffset = cursorPixelX - visibleWidth;
                }
                if (cursorPixelX - textScrollOffset < 0) {
                    textScrollOffset = cursorPixelX;
                }
                if (textScrollOffset < 0) textScrollOffset = 0;

                // Clip all text, selection, and cursor to the visible text area
                nvgSave(vg);
                nvgScissor(vg, margin, 0, visibleWidth, box.size.y);

                // Draw selection highlight behind text
                if (focused && cursor != selection) {
                    int selStart = std::min(cursor, selection);
                    int selEnd = std::max(cursor, selection);
                    float startX = 0.f;
                    float endX = 0.f;
                    if (selStart > 0 && selStart <= (int)text.size()) {
                        float bounds[4];
                        nvgTextBounds(vg, 0, 0, text.substr(0, selStart).c_str(), nullptr, bounds);
                        startX = bounds[2] - bounds[0];
                    }
                    if (selEnd > 0 && selEnd <= (int)text.size()) {
                        float bounds[4];
                        nvgTextBounds(vg, 0, 0, text.substr(0, selEnd).c_str(), nullptr, bounds);
                        endX = bounds[2] - bounds[0];
                    }
                    nvgBeginPath(vg);
                    nvgRect(vg, margin + startX - textScrollOffset, 3,
                            endX - startX, box.size.y - 6);
                    nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x60));  // Crystal selection highlight
                    nvgFill(vg);
                }

                // Draw text (shifted by scroll offset)
                if (!text.empty()) {
                    nvgFillColor(vg, ML_CRYSTAL());  // Crystal text
                    nvgText(vg, margin - textScrollOffset, box.size.y / 2, text.c_str(), nullptr);
                }

                // Draw cursor if focused (always, even when text is empty)
                if (focused) {
                    float drawCursorX = margin + cursorPixelX - textScrollOffset;
                    nvgBeginPath(vg);
                    nvgRect(vg, drawCursorX, 4, 1, box.size.y - 8);
                    nvgFillColor(vg, ML_CRYSTAL());  // Crystal cursor
                    nvgFill(vg);
                }

                nvgRestore(vg);  // Restores scissor
            }
        }
        Widget::drawLayer(args, layer);
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS) {
            if (e.key == GLFW_KEY_ENTER && onEnter) {
                onEnter();
                e.consume(this);
                return;
            }
            if (e.key == GLFW_KEY_ESCAPE && onEscape) {
                onEscape();
                e.consume(this);
                return;
            }
        }
        ui::TextField::onSelectKey(e);
    }
};

// MiniKnob removed - value control is now integrated into OSCMapEntryWidget

// Forward declaration for cross-reference between entry and scroll widgets
struct OSCMapScrollWidget;

// Single entry row in the scrollable list
struct OSCMapEntryWidget : OpaqueWidget {
    OSCMapModule* module = nullptr;
    int entryIndex = -1;

    // For dragging value
    bool draggingValue = false;

    // For reorder drag detection
    OSCMapScrollWidget* scrollParent = nullptr;
    bool reorderPending = false;
    float reorderAccumulatedDeltaY = 0.f;
    static constexpr float REORDER_THRESHOLD = 3.0f;

    // Callback to open edit dialog (set by scroll widget)
    std::function<void(int)> onEditPath = nullptr;
    // Callback to rename entry/folder (set by scroll widget)
    std::function<void(int)> onRenameEntry = nullptr;

    // Column widths as fractions
    static constexpr float PATH_WIDTH = 0.38f;    // OSC path space
    static constexpr float VALUE_WIDTH = 0.18f;   // Wider slider area
    static constexpr float PARAM_WIDTH = 0.31f;   // Parameter name
    static constexpr float CLEAR_WIDTH = 0.065f;
    static constexpr float DELETE_WIDTH = 0.065f;

    OSCMapEntryWidget() {
        box.size.y = mm2px(7.0f);
    }

    void draw(const DrawArgs& args) override {
        // Layer 0: recurse to children only
        Widget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) {
                Widget::drawLayer(args, layer);
                return;
            }

            const auto& entry = module->entries[entryIndex];
            NVGcontext* vg = args.vg;

            // Clip all entry drawing to the visible viewport
            nvgScissor(vg, RECT_ARGS(args.clipBox));

            // Calculate column positions (no knob column anymore)
            float pathEnd = box.size.x * PATH_WIDTH;
            float valueEnd = pathEnd + box.size.x * VALUE_WIDTH;
            float paramEnd = valueEnd + box.size.x * PARAM_WIDTH;

            // Check if this entry is being reorder-dragged
            bool isBeingDragged = isBeingReorderDragged();
            bool isMultiSelected = module->selectedEntries.count(entryIndex) > 0;
            bool isFolderDropTarget = isFolderDragTarget();

            // Background - Lunar Crystal style
            NVGcolor bgColor;
            if (isFolderDropTarget) {
                bgColor = nvgRGBA(0xc8, 0xe0, 0xff, 0x28);  // moon
            } else if (isBeingDragged) {
                bgColor = nvgRGBA(0xc8, 0xe0, 0xff, 0x20);  // moon dim
            } else if (isMultiSelected) {
                bgColor = nvgRGBA(0xc8, 0xe0, 0xff, 0x18);  // moon very dim
            } else if (module->mappingMode && module->selectedEntryIndex == entryIndex) {
                bgColor = nvgRGBA(0xc8, 0xe0, 0xff, 0x1c);  // moon
            } else if (entry.isActive) {
                bgColor = nvgRGBA(0x58, 0xd8, 0xf0, 0x10);  // crystal dim
            } else {
                bgColor = nvgRGBA(0x00, 0x00, 0x00, 0x00);
            }

            nvgBeginPath(vg);
            nvgRect(vg, 0, 0, box.size.x, box.size.y);
            nvgFillColor(vg, bgColor);
            nvgFill(vg);

            // Draw left indicator bar
            if (isBeingDragged) {
                nvgBeginPath(vg);
                nvgRect(vg, 0, 2, 3, box.size.y - 4);
                NVGcolor c = ML_MOON(); c.a = 0.90f;
                nvgFillColor(vg, c); nvgFill(vg);
            } else if (isMultiSelected) {
                nvgBeginPath(vg);
                nvgRect(vg, 0, 2, 3, box.size.y - 4);
                NVGcolor c = ML_MOON(); c.a = 0.90f;
                nvgFillColor(vg, c); nvgFill(vg);
            } else if (isFolderDropTarget) {
                nvgBeginPath(vg);
                nvgRect(vg, 0, 0, box.size.x, box.size.y);
                NVGcolor c = ML_MOON(); c.a = 0.30f;
                nvgStrokeColor(vg, c); nvgStrokeWidth(vg, 2.f); nvgStroke(vg);
            }

            // Draw checkbox circle in edit mode (for multi-select)
            if (module->editMode) {
                float cbX = 8.f, cbY = box.size.y / 2.f, cbR = 4.f;
                nvgBeginPath(vg); nvgCircle(vg, cbX, cbY, cbR);
                if (isMultiSelected) {
                    NVGcolor c = ML_MOON(); c.a = 0.80f;
                    nvgFillColor(vg, c); nvgFill(vg);
                } else {
                    nvgFillColor(vg, nvgRGBA(0,0,0,0)); nvgFill(vg);
                    NVGcolor c = ML_MOON(); c.a = 0.30f;
                    nvgStrokeColor(vg, c); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
                }
            }

            // Check if this is a folder entry
            bool isFolder = entry.isFolder();

            nvgFontSize(vg, 11);

            if (isFolder) {
                // ---- FOLDER RENDERING ----

                // Folder icon and name — 月銀グローで発光
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

                // Folder icon
                mlMoonText(vg, 15, box.size.y / 2, "[F]");

                // Folder name (clipped)
                nvgSave(vg);
                {
                    Rect r = Rect(38, 0, pathEnd - 43, box.size.y).intersect(args.clipBox);
                    nvgScissor(vg, RECT_ARGS(r));
                }
                mlMoonText(vg, 38, box.size.y / 2, entry.folderName.c_str());
                nvgRestore(vg);

                // Item count in dim text
                int itemCount = module->getFolderItemCount(entry.folderId);
                char countBuf[32];
                snprintf(countBuf, sizeof(countBuf), "(%d items)", itemCount);
                nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x60));  // crystal dim
                nvgFontSize(vg, 10);
                nvgText(vg, pathEnd + 4, box.size.y / 2, countBuf, nullptr);

                // Delete button in edit mode (no CLR for folders — just DEL removes folder + contents)
                if (module->editMode) {
                    float btnY = 2;
                    float btnH = box.size.y - 4;

                    float deleteX = paramEnd + 1;
                    float deleteW = box.size.x * (CLEAR_WIDTH + DELETE_WIDTH) - 2;

                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, deleteX, btnY, deleteW, btnH, 2.0f);
                    nvgFillColor(vg, nvgRGB(0x1a, 0x08, 0x10));  // dark ruby tint
                    nvgFill(vg);
                    nvgStrokeColor(vg, ML_RUBY());
                    nvgStrokeWidth(vg, 1.0f);
                    nvgStroke(vg);

                    nvgFillColor(vg, ML_RUBY());  // DEL = ゴールド警告
                    nvgFontSize(vg, 9);
                    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    nvgText(vg, deleteX + deleteW / 2, box.size.y / 2, "DEL", nullptr);
                }
            } else {
                // ---- ENTRY RENDERING (OSC) ----

                // Text color - cyan for OSC
                // マップ済=クリスタル鮮やか / 未マップ=くすんだスレートグレー（色相で区別）
                NVGcolor textColor = entry.isMapped() ? nvgRGB(88,216,240) : nvgRGB(158,172,186);  // 未マップ: スレートグレーを少し濃く(明るく)

                // Draw path (column 1)
                nvgFillColor(vg, textColor);
                nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                nvgSave(vg);
                {
                    Rect r = Rect(15, 0, pathEnd - 20, box.size.y).intersect(args.clipBox);
                    nvgScissor(vg, RECT_ARGS(r));
                }
                nvgText(vg, 15, box.size.y / 2, entry.path.c_str(), nullptr);
                nvgRestore(vg);

                // Draw value (column 2) - neon slider (gold, 数字と統一)
                {
                    float valueX = pathEnd + 2;
                    float valueW = box.size.x * VALUE_WIDTH - 4;
                    float valueY = 2;
                    float valueH = box.size.y - 4;
                    float val = entry.value;

                    // Color scheme: gold (値テキストと同系。面=暗めゴールド/枠=明ゴールド)
                    NVGcolor glowColor = nvgRGBA(255,208,85, 0x30);
                    NVGcolor tickColor = nvgRGBA(255,208,85, 0x14);
                    NVGcolor fillColor = nvgRGB(150,112,30);          // dim gold (数字が読める)
                    NVGcolor borderColor = nvgRGB(255,208,85);        // = ML_GOLD
                    NVGcolor borderDimColor = nvgRGBA(150,112,30,0x60);

                    // Outer glow when dragging
                    if (draggingValue) {
                        NVGpaint glow = nvgBoxGradient(vg, valueX - 1, valueY - 1,
                            valueW + 2, valueH + 2, 3.0f, 4.0f,
                            glowColor, nvgRGBA(0x00, 0x00, 0x00, 0x00));
                        nvgBeginPath(vg);
                        nvgRoundedRect(vg, valueX - 3, valueY - 3, valueW + 6, valueH + 6, 5.0f);
                        nvgFillPaint(vg, glow);
                        nvgFill(vg);
                    }

                    // Dark track background
                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, valueX, valueY, valueW, valueH, 3.0f);
                    nvgFillColor(vg, nvgRGB(0x06, 0x06, 0x0e));
                    nvgFill(vg);

                    // Tick marks on the track
                    nvgStrokeWidth(vg, 0.5f);
                    for (int t = 1; t <= 3; t++) {
                        float tx = valueX + valueW * (t / 4.f);
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, tx, valueY + 2);
                        nvgLineTo(vg, tx, valueY + valueH - 2);
                        nvgStrokeColor(vg, tickColor);
                        nvgStroke(vg);
                    }

                    // Fill bar
                    float fillW = valueW * val;
                    if (fillW > 1) {
                        nvgBeginPath(vg);
                        nvgRoundedRect(vg, valueX, valueY, fillW, valueH, 3.0f);
                        nvgFillColor(vg, fillColor);
                        nvgFill(vg);
                    }

                    // Playhead / cursor line at fill edge
                    if (val > 0.01f && val < 0.99f) {
                        float cursorX = valueX + fillW;
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, cursorX, valueY + 1);
                        nvgLineTo(vg, cursorX, valueY + valueH - 1);
                        nvgStrokeColor(vg, nvgRGBA(0xff, 0xeb, 0xaa, 0xd0));  // pale gold playhead
                        nvgStrokeWidth(vg, 1.5f);
                        nvgStroke(vg);
                    }

                    // Border — brighter when dragging
                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, valueX, valueY, valueW, valueH, 3.0f);
                    nvgStrokeColor(vg, draggingValue ? borderColor : borderDimColor);
                    nvgStrokeWidth(vg, draggingValue ? 1.5f : 1.0f);
                    nvgStroke(vg);

                    // Value text
                    char valueBuf[16];
                    snprintf(valueBuf, sizeof(valueBuf), "%.2f", val);
                    nvgFillColor(vg, ML_GOLD());  // 値表示 = ゴールド
                    nvgFontSize(vg, 10);
                    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    nvgText(vg, valueX + valueW / 2, box.size.y / 2, valueBuf, nullptr);
                }

                // Draw parameter name (column 3)
                if (entry.isMapped()) {
                    Module* targetModule = APP->engine->getModule(entry.targetModuleId);
                    if (targetModule) {
                        std::string paramName = module->getParamName(entryIndex);
                        if (!paramName.empty()) {
                            nvgFillColor(vg, nvgRGB(0x58, 0xd8, 0xf0));
                            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                            nvgSave(vg);
                            Rect r = Rect(valueEnd, 0, paramEnd - valueEnd - 5, box.size.y).intersect(args.clipBox);
                            nvgScissor(vg, RECT_ARGS(r));
                            nvgText(vg, valueEnd + 4, box.size.y / 2, paramName.c_str(), nullptr);
                            nvgRestore(vg);
                        }
                    } else {
                        nvgFillColor(vg, ML_RUBY());  // (deleted) = ゴールド警告
                        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                        nvgText(vg, valueEnd + 4, box.size.y / 2, "(deleted)", nullptr);
                    }
                }

                // Draw Clear and Delete buttons - only in edit mode
                if (module->editMode) {
                    float btnY = 2;
                    float btnH = box.size.y - 4;

                    float clearX = paramEnd + 1;
                    float clearW = box.size.x * CLEAR_WIDTH - 2;

                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, clearX, btnY, clearW, btnH, 2.0f);
                    nvgFillColor(vg, nvgRGB(0x0a, 0x15, 0x18));  // dark crystal tint
                    nvgFill(vg);
                    { NVGcolor c = ML_CRYSTAL(); c.a = 0.66f; nvgStrokeColor(vg, c); }
                    nvgStrokeWidth(vg, 1.0f);
                    nvgStroke(vg);

                    nvgFillColor(vg, ML_CRYSTAL());  // CLR = クリスタル
                    nvgFontSize(vg, 9);
                    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    nvgText(vg, clearX + clearW / 2, box.size.y / 2, "CLR", nullptr);

                    float deleteX = clearX + clearW + 2;
                    float deleteW = box.size.x * DELETE_WIDTH - 2;

                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, deleteX, btnY, deleteW, btnH, 2.0f);
                    nvgFillColor(vg, nvgRGB(0x1a, 0x08, 0x10));  // dark ruby tint
                    nvgFill(vg);
                    nvgStrokeColor(vg, ML_RUBY());
                    nvgStrokeWidth(vg, 1.0f);
                    nvgStroke(vg);

                    nvgFillColor(vg, ML_RUBY());  // X = ゴールド警告
                    nvgFontSize(vg, 11);
                    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    nvgText(vg, deleteX + deleteW / 2, box.size.y / 2, "X", nullptr);
                }
            }

            // Draw separator line - subtle moon
            // 右端いっぱいまで延長（スクロールバー余白の15px分も含めて全幅に）。
            // 縦の表示範囲(clipBox)は維持したまま横スキッサだけ広げる。
            nvgScissor(vg, args.clipBox.pos.x, args.clipBox.pos.y,
                       args.clipBox.size.x + 15.f, args.clipBox.size.y);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, box.size.y - 0.5f);
            nvgLineTo(vg, box.size.x + 15.f, box.size.y - 0.5f);
            nvgStrokeColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0x20));
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            // Reset the outer clipBox scissor
            nvgResetScissor(vg);
        }
        Widget::drawLayer(args, layer);
    }

    void onButton(const ButtonEvent& e) override {
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;

        const auto& entry = module->entries[entryIndex];
        bool isFolder = entry.isFolder();

        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            float pathEnd = box.size.x * PATH_WIDTH;
            float valueEnd = pathEnd + box.size.x * VALUE_WIDTH;
            float paramEnd = valueEnd + box.size.x * PARAM_WIDTH;
            bool ctrlHeld = (APP->window->getMods() & RACK_MOD_MASK) == RACK_MOD_CTRL;

            // ---- CHECKBOX CLICK: MULTI-SELECT (works for entries AND folders) ----
            // Checkbox zone is x=0-15, only in edit mode
            if (module->editMode && e.pos.x < 15.f) {
                bool shiftHeld = (APP->window->getMods() & GLFW_MOD_SHIFT) != 0;
                handleCheckboxClick(shiftHeld);
                e.consume(this);
                return;
            }

            // ---- CTRL/CMD+CLICK: MULTI-SELECT (works for entries AND folders) ----
            // Available in edit mode, on any part of the row except CLR/DEL buttons
            if (ctrlHeld && module->editMode) {
                bool onButtons = e.pos.x >= paramEnd;
                if (!onButtons) {
                    if (module->selectedEntries.count(entryIndex)) {
                        module->selectedEntries.erase(entryIndex);
                    } else {
                        module->selectedEntries.insert(entryIndex);
                    }
                    module->lastCheckboxClickIndex = entryIndex;
                    e.consume(this);
                    return;
                }
            }

            if (isFolder) {
                // ---- FOLDER CLICK HANDLING ----

                // Check delete button in edit mode
                if (module->editMode) {
                    float deleteX = paramEnd + 1;
                    float deleteW = box.size.x * (CLEAR_WIDTH + DELETE_WIDTH) - 2;
                    if (e.pos.x >= deleteX && e.pos.x < deleteX + deleteW) {
                        module->pushUndoSnapshot();
                        module->removeFolder(entryIndex);
                        module->selectedEntries.clear();
                        e.consume(this);
                        return;
                    }
                }

                // Edit mode: reorder/drag on path column
                if (module->editMode && e.pos.x < pathEnd) {
                    if (module->searchFilter.empty()) {
                        reorderPending = true;
                        reorderAccumulatedDeltaY = 0.f;
                    }
                    e.consume(this);
                    return;
                }

                // Normal click: navigate into folder
                module->selectedEntries.clear();
                module->navigateToFolder(entry.folderId);
                e.consume(this);
                return;
            }

            // ---- ENTRY CLICK HANDLING ----

            // Check if click is on path column (in edit mode)
            if (module->editMode && e.pos.x < pathEnd) {
                if (module->searchFilter.empty()) {
                    reorderPending = true;
                    reorderAccumulatedDeltaY = 0.f;
                } else {
                    if (onEditPath) {
                        onEditPath(entryIndex);
                    }
                }
                e.consume(this);
                return;
            }

            // Check if click is on value slider area - start dragging
            if (e.pos.x >= pathEnd && e.pos.x < valueEnd) {
                draggingValue = true;
                APP->window->cursorLock();
                e.consume(this);
                return;
            }

            // Check if click is on Clear or Delete button (in edit mode)
            if (module->editMode) {
                float clearEnd = paramEnd + box.size.x * CLEAR_WIDTH;

                if (e.pos.x >= paramEnd && e.pos.x < clearEnd) {
                    module->pushUndoSnapshot();
                    module->clearMapping(entryIndex);
                    e.consume(this);
                    return;
                }
                if (e.pos.x >= clearEnd) {
                    module->pushUndoSnapshot();
                    module->removeEntry(entryIndex);
                    module->selectedEntries.erase(entryIndex);
                    e.consume(this);
                    return;
                }
            }

            // Normal click: clear selection and handle mapping mode
            if (!ctrlHeld) {
                module->selectedEntries.clear();
            }

            if (module->mappingMode) {
                module->selectedEntryIndex = entryIndex;
            }
            e.consume(this);
        }

        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
            createContextMenu();
            e.consume(this);
        }
    }

    // Defined out-of-line after OSCMapScrollWidget (needs complete type)
    void onDragEnd(const DragEndEvent& e) override;
    void onDragMove(const DragMoveEvent& e) override;

    // Helper: check if this entry is being reorder-dragged (defined out-of-line)
    bool isBeingReorderDragged() const;
    // Helper: check if this folder is a drop target during drag (defined out-of-line)
    bool isFolderDragTarget() const;
    // Helper: handle checkbox click with shift-range selection (defined out-of-line)
    void handleCheckboxClick(bool shiftHeld);

    void onDoubleClick(const DoubleClickEvent& e) override {
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;

        // Double-click on value slider resets to 0.5
        // Since DoubleClickEvent doesn't have position, we reset value if we were dragging
        if (draggingValue) {
            module->entries[entryIndex].value = 0.5f;
            module->entries[entryIndex].isDirty = true;
        }
    }


    void onEnter(const EnterEvent& e) override {
        OpaqueWidget::onEnter(e);
        if (module && entryIndex >= 0 && entryIndex < static_cast<int>(module->entries.size())) {
            if (module->entries[entryIndex].isMapped()) {
                // Only set hover if the target module still exists
                int64_t targetId = module->entries[entryIndex].targetModuleId;
                if (APP->engine->getModule(targetId) != nullptr) {
                    module->hoveredMappingModuleId = targetId;
                }
            }
        }
    }

    void onLeave(const LeaveEvent& e) override {
        OpaqueWidget::onLeave(e);
        if (module) {
            module->hoveredMappingModuleId = -1;
        }
    }

    void createContextMenu() {
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;

        const auto& entry = module->entries[entryIndex];
        Menu* menu = createMenu();

        // Check if this is a multi-select context menu
        bool isMultiAction = module->selectedEntries.size() > 1 && module->selectedEntries.count(entryIndex);
        int selCount = static_cast<int>(module->selectedEntries.size());

        // Capture selected indices for lambdas (copy the set since it may change)
        std::set<int> selectedCopy = module->selectedEntries;

        if (entry.isFolder()) {
            menu->addChild(createMenuLabel(entry.folderName));
            menu->addChild(new MenuSeparator());

            menu->addChild(createMenuItem("Open folder", "", [=]() {
                module->navigateToFolder(entry.folderId);
            }));

            menu->addChild(createMenuItem("Rename folder", "", [=]() {
                if (onRenameEntry) onRenameEntry(entryIndex);
            }));

            // Copy this folder (with all contents, paths only / unmapped)
            menu->addChild(createMenuItem("Copy folder", "", [=]() {
                module->copyFolder(entryIndex);
            }));

            // Paste a previously copied folder INTO this folder
            if (!module->folderClipboard.empty()) {
                int fId = entry.folderId;
                std::string lbl = "Paste folder \"" + module->folderClipboardName + "\" here";
                menu->addChild(createMenuItem(lbl, "", [=]() {
                    module->pushUndoSnapshot();
                    module->pasteFolderInto(fId);
                }));
            }

            menu->addChild(new MenuSeparator());

            // Move to folder submenu
            auto folders = module->getAllFolders();
            if (!folders.empty() || entry.parentFolderId >= 0) {
                std::string moveLabel = isMultiAction
                    ? "Move selected (" + std::to_string(selCount) + ") to..."
                    : "Move to...";
                menu->addChild(createSubmenuItem(moveLabel, "", [=](Menu* subMenu) {
                    // Move to root
                    if (entry.parentFolderId >= 0) {
                        subMenu->addChild(createMenuItem("/ (Root)", "", [=]() {
                            module->pushUndoSnapshot();
                            if (isMultiAction) {
                                // Move all selected items — iterate in reverse to preserve indices
                                std::vector<int> sorted(selectedCopy.begin(), selectedCopy.end());
                                std::sort(sorted.rbegin(), sorted.rend());
                                for (int idx : sorted) {
                                    if (idx >= 0 && idx < static_cast<int>(module->entries.size()))
                                        module->moveToFolder(idx, -1);
                                }
                                module->selectedEntries.clear();
                            } else {
                                module->moveToFolder(entryIndex, -1);
                            }
                        }));
                    }

                    for (const auto& folder : folders) {
                        if (folder.first == entry.folderId) continue;
                        if (module->isFolderDescendant(folder.first, entry.folderId)) continue;
                        if (folder.first == entry.parentFolderId && !isMultiAction) continue;

                        subMenu->addChild(createMenuItem(folder.second, "", [=]() {
                            module->pushUndoSnapshot();
                            if (isMultiAction) {
                                std::vector<int> sorted(selectedCopy.begin(), selectedCopy.end());
                                std::sort(sorted.rbegin(), sorted.rend());
                                for (int idx : sorted) {
                                    if (idx >= 0 && idx < static_cast<int>(module->entries.size())) {
                                        // Skip moving a folder into its own descendant
                                        if (module->entries[idx].isFolder() &&
                                            module->isFolderDescendant(folder.first, module->entries[idx].folderId)) continue;
                                        module->moveToFolder(idx, folder.first);
                                    }
                                }
                                module->selectedEntries.clear();
                            } else {
                                module->moveToFolder(entryIndex, folder.first);
                            }
                        }));
                    }
                }));
            }

            // Paste into this folder
            {
                int clipCount = static_cast<int>(module->clipboard.size());
                if (clipCount > 0) {
                    std::string pasteLabel = "Paste (" + std::to_string(clipCount) + ") here";
                    int fId = entry.folderId;
                    menu->addChild(createMenuItem(pasteLabel, "", [=]() {
                        module->pushUndoSnapshot();
                        module->pasteEntriesIntoFolder(fId);
                    }));
                }
            }

            menu->addChild(new MenuSeparator());
            if (isMultiAction) {
                std::string deleteLabel = "Remove selected (" + std::to_string(selCount) + ")";
                menu->addChild(createMenuItem(deleteLabel, "", [=]() {
                    module->pushUndoSnapshot();
                    module->deleteSelectedEntries();
                }));
            } else {
                menu->addChild(createMenuItem("Remove folder", "", [=]() {
                    module->pushUndoSnapshot();
                    module->removeFolder(entryIndex);
                }));
            }
        } else {
            // Show path for OSC entries
            menu->addChild(createMenuLabel(entry.path));
            if (isMultiAction) {
                std::string selLabel = "(" + std::to_string(selCount) + " selected)";
                menu->addChild(createMenuLabel(selLabel));
            }
            menu->addChild(new MenuSeparator());

            menu->addChild(createMenuItem("Rename", "", [=]() {
                if (onRenameEntry) onRenameEntry(entryIndex);
            }));

            // Copy
            if (isMultiAction) {
                std::string copyLabel = "Copy selected (" + std::to_string(selCount) + ")";
                menu->addChild(createMenuItem(copyLabel, "", [=]() {
                    module->copySelectedEntries();
                }));
            } else {
                menu->addChild(createMenuItem("Copy entry", "", [=]() {
                    module->copySingleEntry(entryIndex);
                }));
            }

            // Paste (only if clipboard has content)
            {
                int clipCount = static_cast<int>(module->clipboard.size());
                if (clipCount > 0) {
                    std::string pasteLabel = "Paste (" + std::to_string(clipCount) + ")";
                    menu->addChild(createMenuItem(pasteLabel, "", [=]() {
                        module->pushUndoSnapshot();
                        module->pasteEntries();
                    }));
                }
            }

            // Paste a copied folder into the CURRENT level
            if (!module->folderClipboard.empty()) {
                std::string lbl = "Paste folder \"" + module->folderClipboardName + "\"";
                menu->addChild(createMenuItem(lbl, "", [=]() {
                    module->pushUndoSnapshot();
                    module->pasteFolderInto(module->currentFolderId);
                }));
            }

            if (isMultiAction) {
                // Check if any selected entry has a mapping
                bool anyMapped = false;
                for (int idx : selectedCopy) {
                    if (idx >= 0 && idx < static_cast<int>(module->entries.size()) && module->entries[idx].isMapped()) {
                        anyMapped = true;
                        break;
                    }
                }
                std::string clearLabel = "Clear mappings (" + std::to_string(selCount) + ")";
                menu->addChild(createMenuItem(clearLabel, "", [=]() {
                    module->pushUndoSnapshot();
                    for (int idx : selectedCopy) {
                        if (idx >= 0 && idx < static_cast<int>(module->entries.size()))
                            module->clearMapping(idx);
                    }
                }, !anyMapped));
            } else {
                menu->addChild(createMenuItem("Clear mapping", "", [=]() {
                    module->pushUndoSnapshot();
                    module->clearMapping(entryIndex);
                }, !entry.isMapped()));
            }

            // Move to folder submenu
            auto folders = module->getAllFolders();
            if (!folders.empty() || entry.parentFolderId >= 0) {
                std::string moveLabel = isMultiAction
                    ? "Move selected (" + std::to_string(selCount) + ") to..."
                    : "Move to...";
                menu->addChild(createSubmenuItem(moveLabel, "", [=](Menu* subMenu) {
                    // Move to root
                    if (entry.parentFolderId >= 0) {
                        subMenu->addChild(createMenuItem("/ (Root)", "", [=]() {
                            module->pushUndoSnapshot();
                            if (isMultiAction) {
                                std::vector<int> sorted(selectedCopy.begin(), selectedCopy.end());
                                std::sort(sorted.rbegin(), sorted.rend());
                                for (int idx : sorted) {
                                    if (idx >= 0 && idx < static_cast<int>(module->entries.size()))
                                        module->moveToFolder(idx, -1);
                                }
                                module->selectedEntries.clear();
                            } else {
                                module->moveToFolder(entryIndex, -1);
                            }
                        }));
                    }

                    for (const auto& folder : folders) {
                        if (folder.first == entry.parentFolderId && !isMultiAction) continue;

                        subMenu->addChild(createMenuItem(folder.second, "", [=]() {
                            module->pushUndoSnapshot();
                            if (isMultiAction) {
                                std::vector<int> sorted(selectedCopy.begin(), selectedCopy.end());
                                std::sort(sorted.rbegin(), sorted.rend());
                                for (int idx : sorted) {
                                    if (idx >= 0 && idx < static_cast<int>(module->entries.size())) {
                                        if (module->entries[idx].isFolder() &&
                                            module->isFolderDescendant(folder.first, module->entries[idx].folderId)) continue;
                                        module->moveToFolder(idx, folder.first);
                                    }
                                }
                                module->selectedEntries.clear();
                            } else {
                                module->moveToFolder(entryIndex, folder.first);
                            }
                        }));
                    }
                }));
            }

            menu->addChild(new MenuSeparator());
            if (isMultiAction) {
                std::string deleteLabel = "Remove selected (" + std::to_string(selCount) + ")";
                menu->addChild(createMenuItem(deleteLabel, "", [=]() {
                    module->pushUndoSnapshot();
                    module->deleteSelectedEntries();
                }));
            } else {
                menu->addChild(createMenuItem("Remove entry", "", [=]() {
                    module->pushUndoSnapshot();
                    module->removeEntry(entryIndex);
                }));
            }
        }

        // Edit mode selection options (available for both folders and entries)
        if (module->editMode) {
            menu->addChild(new MenuSeparator());
            menu->addChild(createMenuItem("Select all in folder", "Cmd/Ctrl+A", [=]() {
                module->selectAllVisibleEntries();
            }));
            menu->addChild(createMenuItem("Unselect all", "", [=]() {
                module->selectedEntries.clear();
            }, module->selectedEntries.empty()));  // Disabled when nothing selected
        }
    }
};

// Minimal scrollbar — outline thumb with grip lines
struct CyberpunkScrollbar : ui::Scrollbar {
    CyberpunkScrollbar() {
        vertical = true;
    }

    void draw(const DrawArgs& args) override {
        NVGcontext* vg = args.vg;

        ScrollWidget* sw = dynamic_cast<ScrollWidget*>(parent);
        if (!sw) return;

        Vec handleOffset = sw->getHandleOffset();
        Vec handleSize = sw->getHandleSize();

        float trackW = box.size.x;
        float trackH = box.size.y;

        // Thumb — outline only
        float thumbH = std::max(14.f, trackH * handleSize.y);
        float thumbY = (trackH - thumbH) * handleOffset.y;

        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0.5f, thumbY + 0.5f, trackW - 1, thumbH - 1, (trackW - 1) / 2);
        nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x40));  // crystal dim
        nvgStrokeWidth(vg, 0.75f);
        nvgStroke(vg);

        // Grip lines in the middle of the thumb
        float mid = thumbY + thumbH / 2;
        if (thumbH > 16) {
            for (int g = -1; g <= 1; g++) {
                float gy = mid + g * 2.5f;
                nvgBeginPath(vg);
                nvgMoveTo(vg, 2.f, gy);
                nvgLineTo(vg, trackW - 2.f, gy);
                nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x30));  // crystal dim
                nvgStrokeWidth(vg, 0.5f);
                nvgStroke(vg);
            }
        }
    }
};

// Scrollable container for entries - extends ScrollWidget directly for proper clipping
// Pattern adapted from OSCelot's OscelotScrollWidget
struct OSCMapScrollWidget : ScrollWidget {
    OSCMapModule* module = nullptr;
    std::vector<OSCMapEntryWidget*> entryWidgets;
    std::function<void(int)> onEditPath = nullptr;  // Callback to edit path
    std::function<void(int)> onRenameEntry = nullptr;  // Callback to rename entry/folder

    // Reorder drag state
    bool isDraggingReorder = false;
    int reorderFromIndex = -1;
    int reorderDropIndex = -1;
    float reorderMouseY = 0.f;
    int dropTargetEntryIndex = -1;  // Module-level index of entry under cursor during drag
    bool dropTargetIsFolder = false;  // True if the drop target is a folder

    OSCMapScrollWidget() {
        // ScrollWidget creates container and scrollbars automatically.
        // Replace the default vertical scrollbar with our cyberpunk version.
        if (verticalScrollbar) {
            removeChild(verticalScrollbar);
            delete verticalScrollbar;
        }
        CyberpunkScrollbar* csb = new CyberpunkScrollbar();
        verticalScrollbar = csb;
        addChild(verticalScrollbar);
    }

    void setModule(OSCMapModule* m) {
        module = m;
    }

    // VCV全体スクロール対策:
    // OSC名＋値ボックスの列にカーソルがある時だけ内部スクロール（イベント消費）し、
    // それ以外の列（パラメータ名・右側余白）では消費せず、ラック全体スクロールへ伝播させる。
    void onHoverScroll(const HoverScrollEvent& e) override {
        float contentW   = box.size.x - 15.f;  // スクロールバー余白を除いた内容幅
        float captureEnd = contentW * (OSCMapEntryWidget::PATH_WIDTH + OSCMapEntryWidget::VALUE_WIDTH);
        if (e.pos.x <= captureEnd) {
            ScrollWidget::onHoverScroll(e);  // 内部スクロール（消費される）
        }
        // それ以外: 何もしない＝消費しない → 親(ラック)へ伝播
    }

    // Begin a reorder drag from the given module-level entry index
    void beginReorderDrag(int moduleIndex) {
        isDraggingReorder = true;
        reorderFromIndex = moduleIndex;

        // Find the display position of this entry (reorderDropIndex is a DISPLAY position, not module index)
        reorderDropIndex = 0;
        float entryHeight = mm2px(7.0f);
        for (size_t i = 0; i < entryWidgets.size(); i++) {
            if (!entryWidgets[i]->visible) continue;
            if (entryWidgets[i]->entryIndex == moduleIndex) {
                reorderMouseY = entryWidgets[i]->box.pos.y + entryHeight / 2.f;
                break;
            }
            reorderDropIndex++;
        }
    }

    // Update the reorder drag with mouse movement
    void updateReorderDrag(float deltaY) {
        if (!isDraggingReorder || !module) return;

        reorderMouseY += deltaY;

        // Auto-scroll when dragging near edges
        float scrollMargin = mm2px(7.0f);
        float relativeY = reorderMouseY - offset.y;

        if (relativeY < scrollMargin && offset.y > 0) {
            offset.y = std::max(0.f, offset.y - 2.f);
            reorderMouseY -= 2.f;  // Keep mouse relative position stable
        } else if (relativeY > box.size.y - scrollMargin) {
            float maxOffset = std::max(0.f, container->box.size.y - box.size.y);
            if (offset.y < maxOffset) {
                offset.y = std::min(maxOffset, offset.y + 2.f);
                reorderMouseY += 2.f;
            }
        }

        // Find which visible entry widget is under the cursor
        dropTargetEntryIndex = -1;
        dropTargetIsFolder = false;
        reorderDropIndex = -1;
        float entryHeight = mm2px(7.0f);

        int visiblePos = 0;
        for (size_t i = 0; i < entryWidgets.size(); i++) {
            if (!entryWidgets[i]->visible) continue;
            float widgetTop = entryWidgets[i]->box.pos.y;
            float widgetBottom = widgetTop + entryHeight;

            if (reorderMouseY >= widgetTop && reorderMouseY < widgetBottom) {
                int eIdx = entryWidgets[i]->entryIndex;
                dropTargetEntryIndex = eIdx;

                // Check if we're dragging a folder
                bool draggingFolder = (reorderFromIndex >= 0 &&
                    reorderFromIndex < static_cast<int>(module->entries.size()) &&
                    module->entries[reorderFromIndex].isFolder());

                // Only treat as "drop INTO folder" when dragging an ENTRY over a folder
                // When dragging a FOLDER over another folder, allow reordering instead
                if (!draggingFolder &&
                    eIdx >= 0 && eIdx < static_cast<int>(module->entries.size())
                    && module->entries[eIdx].isFolder()
                    && eIdx != reorderFromIndex) {
                    // Entry being dragged over a folder = drop INTO folder
                    dropTargetIsFolder = true;
                }

                // Set reorderDropIndex as DISPLAY POSITION (not module index)
                if (!dropTargetIsFolder) {
                    float midpoint = widgetTop + entryHeight / 2.0f;
                    if (reorderMouseY < midpoint) {
                        reorderDropIndex = visiblePos;      // Insert before this item
                    } else {
                        reorderDropIndex = visiblePos + 1;  // Insert after this item
                    }
                }
                break;
            }
            visiblePos++;
        }

        // If cursor didn't land on any entry
        if (dropTargetEntryIndex == -1 && !dropTargetIsFolder) {
            if (reorderMouseY < 0) {
                // Above all entries: drop at top
                reorderDropIndex = 0;
            } else {
                // Below all entries: drop at end
                reorderDropIndex = visiblePos;
            }
        }
    }

    // Finalize the reorder drag
    void endReorderDrag() {
        if (!isDraggingReorder || !module) {
            isDraggingReorder = false;
            return;
        }

        module->pushUndoSnapshot();

        // Check if dropping onto a folder
        if (dropTargetIsFolder && dropTargetEntryIndex >= 0 &&
            dropTargetEntryIndex < static_cast<int>(module->entries.size()) &&
            dropTargetEntryIndex != reorderFromIndex) {

            int targetFolderId = module->entries[dropTargetEntryIndex].folderId;

            // Collect items to move: either multi-selected items or just the dragged item
            std::vector<int> itemsToMove;
            if (!module->selectedEntries.empty() && module->selectedEntries.count(reorderFromIndex)) {
                // Multi-select: move all selected items
                for (int idx : module->selectedEntries) {
                    if (idx >= 0 && idx < static_cast<int>(module->entries.size())) {
                        if (idx == dropTargetEntryIndex) continue;
                        // Prevent moving a folder into its own descendant
                        if (module->entries[idx].isFolder() &&
                            module->isFolderDescendant(targetFolderId, module->entries[idx].folderId)) continue;
                        itemsToMove.push_back(idx);
                    }
                }
            } else {
                // Single item drag: check for circular folder move
                if (module->entries[reorderFromIndex].isFolder() &&
                    module->isFolderDescendant(targetFolderId, module->entries[reorderFromIndex].folderId)) {
                    // Can't move a folder into its own descendant — skip
                } else {
                    itemsToMove.push_back(reorderFromIndex);
                }
            }

            for (int idx : itemsToMove) {
                module->moveToFolder(idx, targetFolderId);
            }

            module->selectedEntries.clear();
        } else if (reorderDropIndex >= 0) {
            // Normal reorder: convert display position back to module-level index
            // Build the current display order (same logic as updateEntries)
            std::vector<int> currentDisplayOrder;
            if (module->searchFilter.empty()) {
                std::vector<int> folderIndices, entryIndices;
                for (size_t i = 0; i < module->entries.size(); i++) {
                    if (module->entries[i].parentFolderId == module->currentFolderId) {
                        if (module->entries[i].isFolder()) folderIndices.push_back(static_cast<int>(i));
                        else entryIndices.push_back(static_cast<int>(i));
                    }
                }
                currentDisplayOrder.insert(currentDisplayOrder.end(), folderIndices.begin(), folderIndices.end());
                currentDisplayOrder.insert(currentDisplayOrder.end(), entryIndices.begin(), entryIndices.end());
            }

            if (!currentDisplayOrder.empty()) {
                // Find display position of the dragged item
                int fromDisplayPos = -1;
                for (size_t i = 0; i < currentDisplayOrder.size(); i++) {
                    if (currentDisplayOrder[i] == reorderFromIndex) {
                        fromDisplayPos = static_cast<int>(i);
                        break;
                    }
                }

                // Determine the boundary between folders and entries in display order
                // (folders are listed first, then entries)
                int firstEntryDisplayPos = 0;
                for (size_t i = 0; i < currentDisplayOrder.size(); i++) {
                    if (!module->entries[currentDisplayOrder[i]].isFolder()) {
                        firstEntryDisplayPos = static_cast<int>(i);
                        break;
                    }
                    firstEntryDisplayPos = static_cast<int>(i) + 1;
                }

                // Convert display drop position to target display position
                int targetDisplayPos = reorderDropIndex;
                if (fromDisplayPos >= 0 && fromDisplayPos < targetDisplayPos) {
                    targetDisplayPos--;  // Adjust for the removed item
                }

                // Clamp: entries can only reorder among entries, folders among folders
                bool draggingFolder = module->entries[reorderFromIndex].isFolder();
                if (draggingFolder) {
                    targetDisplayPos = clamp(targetDisplayPos, 0, std::max(0, firstEntryDisplayPos - 1));
                } else {
                    targetDisplayPos = clamp(targetDisplayPos, firstEntryDisplayPos, static_cast<int>(currentDisplayOrder.size()) - 1);
                }

                if (fromDisplayPos >= 0 && fromDisplayPos != targetDisplayPos) {
                    int fromModuleIdx = reorderFromIndex;
                    int toModuleIdx = currentDisplayOrder[targetDisplayPos];
                    module->reorderEntry(fromModuleIdx, toModuleIdx);
                }
            }
        }

        isDraggingReorder = false;
        reorderFromIndex = -1;
        reorderDropIndex = -1;
        dropTargetEntryIndex = -1;
        dropTargetIsFolder = false;
    }

    void draw(const DrawArgs& args) override {
        // Clip all scroll content to the framework-computed viewport bounds
        nvgScissor(args.vg, RECT_ARGS(args.clipBox));

        // Draw layer 0 only (children's draw() methods)
        // Layer 1 is handled by drawLayer() which is called by the parent ModuleWidget
        Widget::draw(args);

        nvgResetScissor(args.vg);

        // Draw scrollbar outside the clipped region so it's always visible
        if (verticalScrollbar && verticalScrollbar->visible) {
            drawChild(verticalScrollbar, args);
        }
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            // Clip entry content (rendered on layer 1) to viewport bounds
            nvgScissor(args.vg, RECT_ARGS(args.clipBox));

            // Propagate layer 1 to children (entry widgets)
            Widget::drawLayer(args, layer);

            // Draw reorder visual indicators
            if (isDraggingReorder && module) {
                NVGcontext* vg = args.vg;
                float entryWidth = box.size.x - 15;
                float entryHeight = mm2px(7.0f);

                // Draw highlight around the dragged entry's current position
                for (size_t i = 0; i < entryWidgets.size(); i++) {
                    if (entryWidgets[i]->visible && entryWidgets[i]->entryIndex == reorderFromIndex) {
                        float topY = entryWidgets[i]->box.pos.y - offset.y;
                        float bottomY = topY + entryWidgets[i]->box.size.y;

                        // Top line
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, 0, topY);
                        nvgLineTo(vg, entryWidth, topY);
                        nvgStrokeColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0xc0));  // moon
                        nvgStrokeWidth(vg, 2.0f);
                        nvgStroke(vg);

                        // Bottom line
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, 0, bottomY);
                        nvgLineTo(vg, entryWidth, bottomY);
                        nvgStroke(vg);

                        // Small triangles at left edge
                        float triSize = 4.f;
                        nvgFillColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0xc0));  // moon
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, 0, topY - triSize);
                        nvgLineTo(vg, triSize, topY);
                        nvgLineTo(vg, 0, topY + triSize);
                        nvgFill(vg);
                        nvgBeginPath(vg);
                        nvgMoveTo(vg, 0, bottomY - triSize);
                        nvgLineTo(vg, triSize, bottomY);
                        nvgLineTo(vg, 0, bottomY + triSize);
                        nvgFill(vg);

                        // If multi-select is active, draw count badge
                        if (module->selectedEntries.size() > 1 && module->selectedEntries.count(reorderFromIndex)) {
                            std::string countStr = std::to_string(module->selectedEntries.size());
                            float badgeX = entryWidth - 20;
                            float badgeY = topY + 2;
                            float badgeR = 8.f;
                            nvgBeginPath(vg);
                            nvgCircle(vg, badgeX + badgeR, badgeY + badgeR, badgeR);
                            nvgFillColor(vg, ML_CRYSTAL());  // count badge = crystal
                            nvgFill(vg);
                            nvgFontSize(vg, 11);
                            nvgFillColor(vg, nvgRGB(0x00, 0x00, 0x00));
                            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                            nvgText(vg, badgeX + badgeR, badgeY + badgeR, countStr.c_str(), NULL);
                        }
                        break;
                    }
                }

                // Draw insertion line at drop position (when reordering, not dropping into folder)
                if (!dropTargetIsFolder && reorderDropIndex >= 0) {
                    float lineY = reorderDropIndex * entryHeight - offset.y;
                    nvgBeginPath(vg);
                    nvgRect(vg, 4, lineY - 1, entryWidth - 8, 2);
                    nvgFillColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0xc0));  // moon insertion line
                    nvgFill(vg);

                    // Arrow at left edge of insertion line
                    float triSize = 5.f;
                    nvgBeginPath(vg);
                    nvgMoveTo(vg, 0, lineY - triSize);
                    nvgLineTo(vg, triSize + 2, lineY);
                    nvgLineTo(vg, 0, lineY + triSize);
                    nvgFillColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0xc0));  // moon insertion line
                    nvgFill(vg);
                }
            }

            nvgResetScissor(args.vg);
        } else {
            Widget::drawLayer(args, layer);
        }
    }

    void step() override {
        // Update entry widgets based on module state
        if (module) {
            updateEntries();
        }

        ScrollWidget::step();
    }

    static std::string toLower(const std::string& s) {
        std::string out = s;
        for (auto& c : out) c = std::tolower(static_cast<unsigned char>(c));
        return out;
    }

    void updateEntries() {
        if (!module) return;

        // Get visible entries: either current folder contents or search results
        std::vector<int> visibleIndices;
        if (module->searchFilter.empty()) {
            // Show entries in current folder (folders first, then entries)
            std::vector<int> folderIndices;
            std::vector<int> entryIndices;
            for (size_t i = 0; i < module->entries.size(); i++) {
                if (module->entries[i].parentFolderId == module->currentFolderId) {
                    if (module->entries[i].isFolder()) {
                        folderIndices.push_back(static_cast<int>(i));
                    } else {
                        entryIndices.push_back(static_cast<int>(i));
                    }
                }
            }
            // Folders first, then entries
            visibleIndices.insert(visibleIndices.end(), folderIndices.begin(), folderIndices.end());
            visibleIndices.insert(visibleIndices.end(), entryIndices.begin(), entryIndices.end());
        } else {
            // Search across ALL entries and folders (case-insensitive)
            std::string filterLower = toLower(module->searchFilter);
            for (size_t i = 0; i < module->entries.size(); i++) {
                if (module->entries[i].isFolder()) {
                    // Search folder names
                    if (toLower(module->entries[i].folderName).find(filterLower) != std::string::npos) {
                        visibleIndices.push_back(static_cast<int>(i));
                    }
                    continue;
                }
                // Search in OSC path
                bool matchesPath = toLower(module->entries[i].path).find(filterLower) != std::string::npos;
                // Search in mapped parameter name
                std::string paramName = module->getParamName(static_cast<int>(i));
                bool matchesParam = !paramName.empty() && toLower(paramName).find(filterLower) != std::string::npos;

                if (matchesPath || matchesParam) {
                    visibleIndices.push_back(static_cast<int>(i));
                }
            }
        }

        // Resize widget pool
        while (entryWidgets.size() < visibleIndices.size()) {
            OSCMapEntryWidget* w = new OSCMapEntryWidget();
            w->module = module;
            w->onEditPath = onEditPath;          // Pass through the callback
            w->onRenameEntry = onRenameEntry;    // Pass through rename callback
            w->scrollParent = this;              // Set scroll parent for reorder callbacks
            container->addChild(w);
            entryWidgets.push_back(w);
        }

        // Hide excess widgets
        for (size_t i = visibleIndices.size(); i < entryWidgets.size(); i++) {
            entryWidgets[i]->visible = false;
        }

        // Compute display order: during a reorder drag, simulate the move for live preview
        // reorderDropIndex is a DISPLAY POSITION (not a module-level index)
        std::vector<int> displayOrder = visibleIndices;
        if (isDraggingReorder && module->searchFilter.empty() && !dropTargetIsFolder && reorderDropIndex >= 0) {
            auto fromIt = std::find(displayOrder.begin(), displayOrder.end(), reorderFromIndex);
            if (fromIt != displayOrder.end()) {
                int val = *fromIt;
                int fromPos = static_cast<int>(fromIt - displayOrder.begin());
                displayOrder.erase(fromIt);
                // Adjust target position: if dragged item was before the drop position,
                // removing it shifts everything down by one
                int toPos = reorderDropIndex;
                if (fromPos < reorderDropIndex) {
                    toPos--;
                }
                toPos = clamp(toPos, 0, static_cast<int>(displayOrder.size()));
                displayOrder.insert(displayOrder.begin() + toPos, val);
            }
        }

        // Position visible widgets using display order
        float y = 0;
        float entryWidth = box.size.x - 15;  // Leave room for scrollbar
        for (size_t i = 0; i < displayOrder.size(); i++) {
            OSCMapEntryWidget* w = entryWidgets[i];
            w->visible = true;
            w->entryIndex = displayOrder[i];
            w->box.pos = Vec(0, y);
            w->box.size.x = entryWidth;
            y += w->box.size.y;
        }

        // Update container size (inherited from ScrollWidget)
        container->box.size = Vec(entryWidth, y);
    }
};

// Out-of-line definitions for OSCMapEntryWidget methods that need complete OSCMapScrollWidget type
bool OSCMapEntryWidget::isBeingReorderDragged() const {
    return scrollParent && scrollParent->isDraggingReorder
           && scrollParent->reorderFromIndex == entryIndex;
}

bool OSCMapEntryWidget::isFolderDragTarget() const {
    if (!scrollParent || !scrollParent->isDraggingReorder) return false;
    if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return false;
    // This entry is a folder drop target if it's a folder AND the drag cursor is over it
    return module->entries[entryIndex].isFolder()
           && scrollParent->dropTargetEntryIndex == entryIndex
           && scrollParent->reorderFromIndex != entryIndex;
}

void OSCMapEntryWidget::handleCheckboxClick(bool shiftHeld) {
    if (!module) return;

    if (shiftHeld && module->lastCheckboxClickIndex >= 0 && scrollParent) {
        // Shift+click: select range from last clicked to this one
        // Build current display order from visible entry widgets
        std::vector<int> displayOrder;
        for (size_t i = 0; i < scrollParent->entryWidgets.size(); i++) {
            if (scrollParent->entryWidgets[i]->visible) {
                displayOrder.push_back(scrollParent->entryWidgets[i]->entryIndex);
            }
        }
        int fromPos = -1, toPos = -1;
        for (size_t i = 0; i < displayOrder.size(); i++) {
            if (displayOrder[i] == module->lastCheckboxClickIndex) fromPos = static_cast<int>(i);
            if (displayOrder[i] == entryIndex) toPos = static_cast<int>(i);
        }
        if (fromPos >= 0 && toPos >= 0) {
            int startPos = std::min(fromPos, toPos);
            int endPos = std::max(fromPos, toPos);
            for (int p = startPos; p <= endPos; p++) {
                module->selectedEntries.insert(displayOrder[p]);
            }
        }
    } else {
        // Normal click: toggle this entry's selection
        if (module->selectedEntries.count(entryIndex)) {
            module->selectedEntries.erase(entryIndex);
        } else {
            module->selectedEntries.insert(entryIndex);
        }
    }
    module->lastCheckboxClickIndex = entryIndex;
}

void OSCMapEntryWidget::onDragEnd(const DragEndEvent& e) {
    if (draggingValue) {
        draggingValue = false;
        APP->window->cursorUnlock();
        return;
    }

    if (reorderPending) {
        // Mouse released without enough vertical movement — treat as click
        reorderPending = false;
        if (module && module->editMode && entryIndex >= 0 && entryIndex < static_cast<int>(module->entries.size())) {
            if (module->entries[entryIndex].isFolder()) {
                // For folders in edit mode (non-rename), click-release navigates in
                module->navigateToFolder(module->entries[entryIndex].folderId);
            } else {
                // For entries, open edit dialog
                if (onEditPath) {
                    onEditPath(entryIndex);
                }
            }
        }
        return;
    }

    // Finalize reorder drag
    if (scrollParent && scrollParent->isDraggingReorder) {
        scrollParent->endReorderDrag();
    }
}

void OSCMapEntryWidget::onDragMove(const DragMoveEvent& e) {
    // Value slider drag (existing behavior)
    if (draggingValue) {
        if (!module || entryIndex < 0 ||
            entryIndex >= static_cast<int>(module->entries.size())) return;

        float sensitivity = 200.0f;
        float delta = e.mouseDelta.x / sensitivity;

        if ((APP->window->getMods() & RACK_MOD_MASK) == RACK_MOD_CTRL) {
            delta /= 10.0f;
        }

        module->entries[entryIndex].value = clamp(module->entries[entryIndex].value + delta, 0.0f, 1.0f);
        module->entries[entryIndex].isDirty = true;
        return;
    }

    // Reorder drag detection: accumulate vertical movement until threshold
    if (reorderPending) {
        reorderAccumulatedDeltaY += e.mouseDelta.y;
        if (std::abs(reorderAccumulatedDeltaY) > REORDER_THRESHOLD) {
            reorderPending = false;
            if (scrollParent) {
                scrollParent->beginReorderDrag(entryIndex);
            }
        }
        return;
    }

    // Active reorder: forward mouse delta to scroll widget
    if (scrollParent && scrollParent->isDraggingReorder) {
        scrollParent->updateReorderDrag(e.mouseDelta.y);
    }
}

// Button with label - cyberpunk style
struct OSCMapButton : OpaqueWidget {
    std::string label;
    std::function<void()> onClick = nullptr;
    bool isToggle = false;
    bool* toggleState = nullptr;
    NVGcolor activeColor = ML_CRYSTAL();  // (未使用: 実描画はクリスタル固定)

    OSCMapButton() {
        box.size = Vec(mm2px(20.0f), mm2px(7.5f));
    }

    void draw(const DrawArgs& args) override {
        NVGcontext* vg = args.vg;
        bool active = toggleState ? *toggleState : false;

        // 背景
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f);
        NVGcolor bg = ML_BG(); bg.a = 0.92f;
        nvgFillColor(vg, bg); nvgFill(vg);

        if (active) {
            // アクティブ: クリスタルグロー枠
            NVGcolor c1 = ML_CRYSTAL(); c1.a = 0.60f;
            nvgStrokeWidth(vg, 3.f); nvgStrokeColor(vg, c1);
            nvgBeginPath(vg); nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f); nvgStroke(vg);
            NVGcolor c2 = ML_CRYSTAL(); c2.a = 0.90f;
            nvgStrokeWidth(vg, 1.f); nvgStrokeColor(vg, c2);
            nvgBeginPath(vg); nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f); nvgStroke(vg);
        } else {
            // 非アクティブ: 月銀 dim 枠
            NVGcolor c = ML_MOON(); c.a = 0.30f;
            nvgStrokeWidth(vg, 0.8f); nvgStrokeColor(vg, c);
            nvgBeginPath(vg); nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f); nvgStroke(vg);
        }

        // ラベルは drawLayer(layer=1) で発光描画する
        // (アクティブ=クリスタル発光 / 非アクティブ=月銀発光、デバイス名と同じ)
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer != 1) return;
        bool active = toggleState ? *toggleState : false;
        NVGcontext* vg = args.vg;
        // ラベル発光: アクティブ=クリスタル / 非アクティブ=月銀(デバイス名と同じ発光)
        auto font = APP->window->loadFont(rack::asset::system("res/fonts/ShareTechMono-Regular.ttf"));
        if (font) nvgFontFaceId(vg, font->handle);
        nvgFontSize(vg, 9.f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        if (active)
            mlCrystalText(vg, box.size.x / 2, box.size.y / 2, label.c_str());
        else
            mlMoonText(vg, box.size.x / 2, box.size.y / 2, label.c_str());
    }

    void onButton(const ButtonEvent& e) override {
        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            if (onClick) onClick();
            e.consume(this);
        }
    }
};

// Lunar Crystal status lights (RECV = miya teal, MAPPING = crystal)
struct MlRecvLight : GrayModuleLightWidget {
    MlRecvLight() { addBaseColor(nvgRGB( 48, 229, 140)); }   // jade green (受信=緑, Lunar Crystal調和)
    // 既定より強い発光ハロー（緑ドットをもう少し光らせる）
    void drawHalo(const DrawArgs& args) override {
        if (args.fb != NULL) return;
        const float halo = rack::settings::haloBrightness;
        if (halo == 0.f) return;
        float radius  = std::min(box.size.x, box.size.y) / 2.f;
        float oradius = radius + 14.f;                    // ブルームの広がり（小さめ）
        nvgBeginPath(args.vg);
        nvgRect(args.vg, radius - oradius, radius - oradius, 2.f * oradius, 2.f * oradius);
        NVGcolor icol = color; icol.a *= std::min(halo * 1.8f, 1.f);  // 中心の強さ（控えめ）
        NVGcolor ocol = nvgRGBA(0, 0, 0, 0);
        NVGpaint paint = nvgRadialGradient(args.vg, radius, radius, radius, oradius, icol, ocol);
        nvgFillPaint(args.vg, paint);
        nvgGlobalCompositeOperation(args.vg, NVG_LIGHTER);
        nvgFill(args.vg);
    }
};
struct MlMapLight  : GrayModuleLightWidget { MlMapLight()  { addBaseColor(nvgRGB( 88, 216, 240)); } };

// Undo/Redo button with curved arrow icon
struct UndoRedoButton : OpaqueWidget {
    enum Mode { UNDO, REDO };
    Mode mode = UNDO;
    OSCMapModule* module = nullptr;
    std::function<void()> onClick = nullptr;

    UndoRedoButton() {
        box.size = Vec(mm2px(9.0f), mm2px(7.5f));
    }

    bool isEnabled() const {
        if (!module) return false;
        return mode == UNDO ? module->canUndo() : module->canRedo();
    }

    void draw(const DrawArgs& args) override {
        NVGcontext* vg = args.vg;
        bool enabled = isEnabled();

        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f);
        NVGcolor bg = ML_BG(); bg.a = 0.92f;
        nvgFillColor(vg, bg); nvgFill(vg);

        NVGcolor bdr = ML_MOON(); bdr.a = enabled ? 0.22f : 0.10f;
        nvgStrokeWidth(vg, 0.8f); nvgStrokeColor(vg, bdr);
        nvgBeginPath(vg); nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 2.f); nvgStroke(vg);

        NVGcolor iconColor = ML_CRYSTAL();
        iconColor.a = enabled ? 0.75f : 0.22f;
        drawArrow(vg, iconColor);
    }

    // Draw undo/redo arrow icon based on UXWing circular arrow SVGs
    // (uxwing.com/undo-arrow-icon, uxwing.com/redo-arrow-icon — free for commercial use)
    // Original viewBox: 0 0 122.04 122.88, scaled to fit button with padding
    void drawArrow(NVGcontext* vg, NVGcolor color) {
        float pad = 4.0f;
        float iconW = box.size.x - pad * 2;
        float iconH = box.size.y - pad * 2;
        float s = std::min(iconW / 122.04f, iconH / 122.88f);
        float ox = pad + (iconW - 122.04f * s) / 2.f;
        float oy = pad + (iconH - 122.88f * s) / 2.f;

        // Helper lambda: scale SVG coords to widget coords
        auto sx = [&](float x) { return ox + x * s; };
        auto sy = [&](float y) { return oy + y * s; };

        nvgFillColor(vg, color);

        if (mode == UNDO) {
            // Undo arrow — counterclockwise circular arrow with arrowhead top-left
            nvgBeginPath(vg);
            // Arrowhead triangle (top-left area)
            nvgMoveTo(vg, sx(4.73f), sy(9.3f));
            nvgLineTo(vg, sx(4.73f), sy(48.58f));
            nvgLineTo(vg, sx(44.01f), sy(48.58f));
            nvgLineTo(vg, sx(48.64f), sy(48.58f));
            nvgLineTo(vg, sx(45.37f), sy(45.30f));
            nvgLineTo(vg, sx(33.91f), sy(33.85f));
            // Transition into the circular arc body
            nvgBezierTo(vg, sx(34.67f), sy(33.12f), sx(35.45f), sy(32.41f), sx(36.27f), sy(31.74f));
            nvgBezierTo(vg, sx(37.35f), sy(30.86f), sx(38.49f), sy(30.02f), sx(39.65f), sy(29.26f));
            nvgBezierTo(vg, sx(45.67f), sy(25.34f), sx(52.86f), sy(23.05f), sx(60.59f), sy(23.05f));
            nvgLineTo(vg, sx(60.60f), sy(23.05f));
            nvgLineTo(vg, sx(60.60f), sy(23.04f));
            nvgBezierTo(vg, sx(71.19f), sy(23.04f), sx(80.78f), sy(27.34f), sx(87.72f), sy(34.28f));
            nvgBezierTo(vg, sx(94.66f), sy(41.22f), sx(98.96f), sy(50.81f), sx(98.96f), sy(61.39f));
            nvgLineTo(vg, sx(98.95f), sy(61.39f));
            nvgLineTo(vg, sx(98.95f), sy(61.44f));
            nvgLineTo(vg, sx(98.96f), sy(61.44f));
            nvgBezierTo(vg, sx(98.96f), sy(72.03f), sx(94.66f), sy(81.63f), sx(87.72f), sy(88.56f));
            nvgBezierTo(vg, sx(80.78f), sy(95.50f), sx(71.19f), sy(99.80f), sx(60.61f), sy(99.80f));
            nvgLineTo(vg, sx(60.61f), sy(99.79f));
            nvgLineTo(vg, sx(60.53f), sy(99.79f));
            nvgLineTo(vg, sx(60.53f), sy(99.80f));
            nvgBezierTo(vg, sx(56.83f), sy(99.80f), sx(53.14f), sy(99.26f), sx(49.60f), sy(98.21f));
            nvgBezierTo(vg, sx(47.65f), sy(97.63f), sx(45.73f), sy(96.88f), sx(43.89f), sy(95.99f));
            nvgBezierTo(vg, sx(34.50f), sy(91.45f), sx(27.24f), sy(83.19f), sx(24.02f), sy(73.12f));
            nvgLineTo(vg, sx(23.59f), sy(71.79f));
            nvgLineTo(vg, sx(0.0f), sy(71.82f));
            nvgLineTo(vg, sx(0.47f), sy(74.12f));
            nvgLineTo(vg, sx(0.48f), sy(74.18f));
            nvgLineTo(vg, sx(0.48f), sy(74.19f));
            nvgBezierTo(vg, sx(1.28f), sy(78.03f), sx(2.48f), sy(81.81f), sx(4.01f), sy(85.43f));
            nvgLineTo(vg, sx(4.01f), sy(85.44f));
            nvgBezierTo(vg, sx(5.52f), sy(88.99f), sx(7.39f), sy(92.42f), sx(9.54f), sy(95.63f));
            nvgBezierTo(vg, sx(20.57f), sy(112.06f), sx(39.32f), sy(122.88f), sx(60.59f), sy(122.88f));
            nvgLineTo(vg, sx(60.60f), sy(122.88f));
            nvgLineTo(vg, sx(60.60f), sy(122.87f));
            nvgBezierTo(vg, sx(77.56f), sy(122.87f), sx(92.93f), sy(115.99f), sx(104.03f), sy(104.88f));
            nvgLineTo(vg, sx(104.03f), sy(104.87f));
            nvgBezierTo(vg, sx(115.13f), sy(93.76f), sx(122.01f), sy(78.42f), sx(122.01f), sy(61.47f));
            nvgLineTo(vg, sx(122.02f), sy(61.47f));
            nvgLineTo(vg, sx(122.02f), sy(61.42f));
            nvgLineTo(vg, sx(122.01f), sy(61.42f));
            nvgBezierTo(vg, sx(122.01f), sy(44.46f), sx(115.13f), sy(29.10f), sx(104.01f), sy(17.99f));
            nvgBezierTo(vg, sx(92.93f), sy(6.89f), sx(77.58f), sy(0.02f), sx(60.63f), sy(0.01f));
            nvgLineTo(vg, sx(60.63f), sy(0.0f));
            nvgLineTo(vg, sx(60.57f), sy(0.0f));
            nvgLineTo(vg, sx(60.57f), sy(0.01f));
            nvgBezierTo(vg, sx(51.86f), sy(0.01f), sx(43.56f), sy(1.83f), sx(36.06f), sy(5.11f));
            nvgBezierTo(vg, sx(34.85f), sy(5.64f), sx(33.64f), sy(6.22f), sx(32.46f), sy(6.82f));
            nvgBezierTo(vg, sx(26.98f), sy(9.65f), sx(21.99f), sy(13.28f), sx(17.63f), sy(17.56f));
            nvgLineTo(vg, sx(8.0f), sy(7.95f));
            nvgLineTo(vg, sx(4.73f), sy(4.67f));
            nvgLineTo(vg, sx(4.73f), sy(9.30f));
            nvgClosePath(vg);
            nvgFill(vg);
        } else {
            // Redo arrow — clockwise circular arrow with arrowhead top-right
            nvgBeginPath(vg);
            nvgMoveTo(vg, sx(117.31f), sy(9.3f));
            nvgLineTo(vg, sx(117.31f), sy(48.58f));
            nvgLineTo(vg, sx(78.03f), sy(48.58f));
            nvgLineTo(vg, sx(73.40f), sy(48.58f));
            nvgLineTo(vg, sx(76.67f), sy(45.30f));
            nvgLineTo(vg, sx(88.12f), sy(33.85f));
            nvgBezierTo(vg, sx(87.37f), sy(33.12f), sx(86.58f), sy(32.41f), sx(85.76f), sy(31.74f));
            nvgBezierTo(vg, sx(84.68f), sy(30.86f), sx(83.54f), sy(30.02f), sx(82.38f), sy(29.26f));
            nvgBezierTo(vg, sx(76.36f), sy(25.33f), sx(69.17f), sy(23.05f), sx(61.44f), sy(23.05f));
            nvgLineTo(vg, sx(61.43f), sy(23.05f));
            nvgLineTo(vg, sx(61.43f), sy(23.04f));
            nvgBezierTo(vg, sx(50.84f), sy(23.04f), sx(41.25f), sy(27.34f), sx(34.31f), sy(34.28f));
            nvgBezierTo(vg, sx(27.37f), sy(41.22f), sx(23.07f), sy(50.81f), sx(23.07f), sy(61.39f));
            nvgLineTo(vg, sx(23.08f), sy(61.39f));
            nvgLineTo(vg, sx(23.08f), sy(61.44f));
            nvgLineTo(vg, sx(23.07f), sy(61.44f));
            nvgBezierTo(vg, sx(23.07f), sy(72.03f), sx(27.37f), sy(81.63f), sx(34.31f), sy(88.56f));
            nvgBezierTo(vg, sx(41.25f), sy(95.50f), sx(50.84f), sy(99.80f), sx(61.42f), sy(99.80f));
            nvgLineTo(vg, sx(61.42f), sy(99.79f));
            nvgLineTo(vg, sx(61.50f), sy(99.79f));
            nvgLineTo(vg, sx(61.50f), sy(99.80f));
            nvgBezierTo(vg, sx(65.20f), sy(99.80f), sx(68.89f), sy(99.26f), sx(72.43f), sy(98.21f));
            nvgBezierTo(vg, sx(74.38f), sy(97.63f), sx(76.30f), sy(96.88f), sx(78.14f), sy(95.99f));
            nvgBezierTo(vg, sx(87.53f), sy(91.45f), sx(94.79f), sy(83.19f), sx(98.01f), sy(73.12f));
            nvgLineTo(vg, sx(98.44f), sy(71.79f));
            nvgLineTo(vg, sx(122.05f), sy(71.79f));
            nvgLineTo(vg, sx(121.58f), sy(74.09f));
            nvgLineTo(vg, sx(121.57f), sy(74.15f));
            nvgLineTo(vg, sx(121.57f), sy(74.16f));
            nvgBezierTo(vg, sx(120.76f), sy(78.00f), sx(119.56f), sy(81.78f), sx(118.03f), sy(85.40f));
            nvgLineTo(vg, sx(118.03f), sy(85.41f));
            nvgBezierTo(vg, sx(116.53f), sy(88.96f), sx(114.66f), sy(92.39f), sx(112.51f), sy(95.60f));
            nvgBezierTo(vg, sx(101.49f), sy(112.03f), sx(82.73f), sy(122.86f), sx(61.46f), sy(122.86f));
            nvgLineTo(vg, sx(61.44f), sy(122.86f));
            nvgLineTo(vg, sx(61.44f), sy(122.85f));
            nvgBezierTo(vg, sx(44.48f), sy(122.85f), sx(29.11f), sy(115.97f), sx(18.01f), sy(104.86f));
            nvgLineTo(vg, sx(18.01f), sy(104.85f));
            nvgBezierTo(vg, sx(6.91f), sy(93.74f), sx(0.03f), sy(78.39f), sx(0.02f), sy(61.44f));
            nvgLineTo(vg, sx(0.01f), sy(61.44f));
            nvgLineTo(vg, sx(0.01f), sy(61.39f));
            nvgLineTo(vg, sx(0.02f), sy(61.39f));
            nvgBezierTo(vg, sx(0.02f), sy(44.43f), sx(6.90f), sy(29.07f), sx(18.02f), sy(17.96f));
            nvgBezierTo(vg, sx(29.11f), sy(6.89f), sx(44.46f), sy(0.02f), sx(61.41f), sy(0.01f));
            nvgLineTo(vg, sx(61.41f), sy(0.0f));
            nvgLineTo(vg, sx(61.47f), sy(0.0f));
            nvgLineTo(vg, sx(61.47f), sy(0.01f));
            nvgBezierTo(vg, sx(70.18f), sy(0.01f), sx(78.48f), sy(1.84f), sx(85.98f), sy(5.11f));
            nvgBezierTo(vg, sx(87.19f), sy(5.64f), sx(88.41f), sy(6.21f), sx(89.58f), sy(6.82f));
            nvgBezierTo(vg, sx(95.06f), sy(9.65f), sx(100.05f), sy(13.28f), sx(104.41f), sy(17.56f));
            nvgLineTo(vg, sx(114.02f), sy(7.95f));
            nvgLineTo(vg, sx(117.29f), sy(4.68f));
            nvgLineTo(vg, sx(117.31f), sy(9.30f));
            nvgClosePath(vg);
            nvgFill(vg);
        }
    }

    void onButton(const ButtonEvent& e) override {
        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            if (isEnabled() && onClick) {
                onClick();
            }
            e.consume(this);
        }
    }
};

// Modal backdrop — covers the full module, dims the background, and closes dialog on click outside
struct DialogBackdrop : OpaqueWidget {
    bool closeRequested = false;

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;
            // Semi-transparent dark overlay to simulate background blur/dim
            nvgBeginPath(vg);
            nvgRect(vg, 0, 0, box.size.x, box.size.y);
            nvgFillColor(vg, nvgRGBA(0x02, 0x02, 0x06, 0xB0));
            nvgFill(vg);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void onButton(const ButtonEvent& e) override {
        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            // Defer close to next step() to avoid use-after-free (deleting 'this' during event handling)
            closeRequested = true;
            e.consume(this);
            return;
        }
        OpaqueWidget::onButton(e);
    }
};

// Dialog for entering new OSC path
struct NewOSCPathDialog : OpaqueWidget {
    OSCMapModule* module = nullptr;
    DialogTextField* textField = nullptr;
    std::function<void()> onClose = nullptr;
    bool focusPending = true;

    NewOSCPathDialog() {
        box.size = Vec(250, 80);

        // Text field with Enter/Escape handling
        textField = new DialogTextField();
        textField->box.pos = Vec(10, 30);
        textField->box.size = Vec(230, 25);
        textField->placeholder = "/osc/path";
        addChild(textField);
    }

    void setup() {
        // Wire up Enter/Escape callbacks (called after module and onClose are set)
        textField->onEnter = [this]() {
            if (module && !textField->text.empty()) {
                module->pushUndoSnapshot();
                module->addEntry(textField->text);
            }
            if (onClose) onClose();
        };
        textField->onEscape = [this]() {
            if (onClose) onClose();
        };
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Background - cyberpunk style
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x08, 0x08, 0x0c));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Title — moon
            nvgFillColor(vg, ML_MOON());
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgText(vg, 10, 8, "ENTER OSC PATH:", nullptr);

            // Instructions — crystal dim
            { NVGcolor c = ML_CRYSTAL(); c.a = 0.45f; nvgFillColor(vg, c); }
            nvgFontSize(vg, 11);
            nvgText(vg, 10, 60, "[ENTER] Add  [ESC] Cancel", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        // Center in parent
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        // Auto-focus text field on first step after creation
        if (focusPending) {
            APP->event->setSelectedWidget(textField);
            textField->cursor = textField->text.size();
            textField->selection = textField->cursor;
            focusPending = false;
        }
        OpaqueWidget::step();
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        // Handle ENTER when dialog or text field has focus
        if (e.action == GLFW_PRESS) {
            if (e.key == GLFW_KEY_ENTER) {
                if (module && !textField->text.empty()) {
                    module->pushUndoSnapshot();
                    module->addEntry(textField->text);
                }
                if (onClose) onClose();
                e.consume(this);
                return;
            }
        }
        OpaqueWidget::onSelectKey(e);
    }
};

// Dialog for editing existing OSC path
struct EditOSCPathDialog : OpaqueWidget {
    OSCMapModule* module = nullptr;
    int entryIndex = -1;
    DialogTextField* textField = nullptr;
    std::function<void()> onClose = nullptr;
    bool focusPending = true;

    EditOSCPathDialog() {
        box.size = Vec(250, 80);

        textField = new DialogTextField();
        textField->box.pos = Vec(10, 30);
        textField->box.size = Vec(230, 25);
        addChild(textField);
    }

    void setup(const std::string& currentPath) {
        textField->text = currentPath;
        textField->selectAll();

        textField->onEnter = [this]() {
            applyEdit();
            if (onClose) onClose();
        };
        textField->onEscape = [this]() {
            if (onClose) onClose();
        };
    }

    void applyEdit() {
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;
        if (textField->text.empty()) return;

        std::string newPath = textField->text;
        std::string oldPath = module->entries[entryIndex].path;

        if (newPath != oldPath) {
            module->pushUndoSnapshot();
            module->entries[entryIndex].path = newPath;
            module->rebuildPathToIndex();
        }
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Background - cyberpunk style
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x08, 0x08, 0x0c));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Title — moon
            nvgFillColor(vg, ML_MOON());
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgText(vg, 10, 8, "EDIT OSC LABEL:", nullptr);

            // Instructions — crystal dim
            { NVGcolor c = ML_CRYSTAL(); c.a = 0.45f; nvgFillColor(vg, c); }
            nvgFontSize(vg, 11);
            nvgText(vg, 10, 60, "[ENTER] Save  [ESC] Cancel", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        // Center in parent
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        // Auto-focus text field on first step after creation
        if (focusPending) {
            APP->event->setSelectedWidget(textField);
            textField->cursor = textField->text.size();
            textField->selection = textField->cursor;
            focusPending = false;
        }
        OpaqueWidget::step();
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        // Handle ENTER when dialog or text field has focus
        if (e.action == GLFW_PRESS) {
            if (e.key == GLFW_KEY_ENTER) {
                applyEdit();
                if (onClose) onClose();
                e.consume(this);
                return;
            }
        }
        OpaqueWidget::onSelectKey(e);
    }
};

// Success dialog for save confirmation - cyberpunk styled
struct SuccessDialog : OpaqueWidget {
    std::function<void()> onClose = nullptr;

    SuccessDialog() {
        box.size = Vec(280, 100);
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Background - cyberpunk style
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x08, 0x08, 0x0c));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Success title — miya 発光
            nvgFontSize(vg, 16);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
            mlMiyaText(vg, box.size.x / 2, 15, "SUCCESS!");

            // Message — crystal 発光
            nvgFontSize(vg, 12);
            mlCrystalText(vg, box.size.x / 2, 38, "Your configuration has been saved.");

            // OK button area
            float btnX = box.size.x / 2 - 30;
            float btnY = 60;
            float btnW = 60;
            float btnH = 25;

            // Button background — crystal tint + crystal border
            nvgBeginPath(vg);
            nvgRoundedRect(vg, btnX, btnY, btnW, btnH, 3.0f);
            { NVGcolor c = ML_CRYSTAL(); c.a = 0.12f; nvgFillColor(vg, c); }
            nvgFill(vg);
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            // Button text — crystal
            nvgFillColor(vg, ML_CRYSTAL());
            nvgFontSize(vg, 13);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgText(vg, box.size.x / 2, btnY + btnH / 2, "OK", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        // Center in parent
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        OpaqueWidget::step();
    }

    void onButton(const ButtonEvent& e) override {
        // Always consume button events to prevent them from propagating
        e.consume(this);

        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            // Check if click is on the OK button
            float btnX = box.size.x / 2 - 30;
            float btnY = 60;
            float btnW = 60;
            float btnH = 25;

            if (e.pos.x >= btnX && e.pos.x <= btnX + btnW &&
                e.pos.y >= btnY && e.pos.y <= btnY + btnH) {
                if (onClose) onClose();
            }
        }
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        // Close on ENTER or ESC
        if (e.action == GLFW_PRESS) {
            if (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_ESCAPE) {
                if (onClose) onClose();
                e.consume(this);
                return;
            }
        }
        OpaqueWidget::onSelectKey(e);
    }
};

// Dialog for creating a new folder - yellow themed
struct NewFolderDialog : OpaqueWidget {
    OSCMapModule* module = nullptr;
    DialogTextField* textField = nullptr;
    std::function<void()> onClose = nullptr;
    bool focusPending = true;

    NewFolderDialog() {
        box.size = Vec(250, 80);

        textField = new DialogTextField();
        textField->box.pos = Vec(10, 30);
        textField->box.size = Vec(230, 25);
        textField->placeholder = "Folder name";
        addChild(textField);
    }

    void setup() {
        textField->onEnter = [this]() {
            if (module && !textField->text.empty()) {
                module->pushUndoSnapshot();
                module->addFolder(textField->text);
            }
            if (onClose) onClose();
        };
        textField->onEscape = [this]() {
            if (onClose) onClose();
        };
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Background
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x08, 0x08, 0x0c));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Title — moon
            nvgFillColor(vg, ML_MOON());
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgText(vg, 10, 8, "NEW FOLDER:", nullptr);

            // Instructions — crystal dim
            { NVGcolor c = ML_CRYSTAL(); c.a = 0.45f; nvgFillColor(vg, c); }
            nvgFontSize(vg, 11);
            nvgText(vg, 10, 60, "[ENTER] Create  [ESC] Cancel", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        if (focusPending) {
            APP->event->setSelectedWidget(textField);
            textField->cursor = textField->text.size();
            textField->selection = textField->cursor;
            focusPending = false;
        }
        OpaqueWidget::step();
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS) {
            if (e.key == GLFW_KEY_ENTER) {
                if (module && !textField->text.empty()) {
                    module->pushUndoSnapshot();
                    module->addFolder(textField->text);
                }
                if (onClose) onClose();
                e.consume(this);
                return;
            }
        }
        OpaqueWidget::onSelectKey(e);
    }
};

// Forward declaration for OSCMapWidget (needed by dialogs)
struct OSCMapWidget;

// Dialog for renaming a folder or OSC entry - yellow themed
struct RenameDialog : OpaqueWidget {
    OSCMapModule* module = nullptr;
    int entryIndex = -1;
    DialogTextField* textField = nullptr;
    std::function<void()> onClose = nullptr;
    bool focusPending = true;
    bool isFolder = false;

    RenameDialog() {
        box.size = Vec(250, 80);

        textField = new DialogTextField();
        textField->box.pos = Vec(10, 30);
        textField->box.size = Vec(230, 25);
        addChild(textField);
    }

    void setup(const std::string& currentName, bool folder) {
        isFolder = folder;
        textField->text = currentName;
        textField->selectAll();

        textField->onEnter = [this]() {
            applyRename();
            if (onClose) onClose();
        };
        textField->onEscape = [this]() {
            if (onClose) onClose();
        };
    }

    void applyRename() {
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;
        if (textField->text.empty()) return;

        if (isFolder) {
            // Only push snapshot if name actually changes
            if (textField->text != module->entries[entryIndex].folderName) {
                module->pushUndoSnapshot();
            }
            module->renameFolder(entryIndex, textField->text);
        } else {
            // Rename OSC entry path
            std::string newPath = textField->text;
            std::string oldPath = module->entries[entryIndex].path;

            if (newPath != oldPath) {
                module->pushUndoSnapshot();
                module->entries[entryIndex].path = newPath;
                module->rebuildPathToIndex();
            }
        }
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 3.0f);
            nvgFillColor(vg, nvgRGB(0x08, 0x08, 0x0c));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Title — moon
            nvgFillColor(vg, ML_MOON());
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            const char* title = isFolder ? "RENAME FOLDER:" : "RENAME OSC PATH:";
            nvgText(vg, 10, 8, title, nullptr);

            // Instructions — crystal dim
            { NVGcolor c = ML_CRYSTAL(); c.a = 0.45f; nvgFillColor(vg, c); }
            nvgFontSize(vg, 11);
            nvgText(vg, 10, 60, "[ENTER] Save  [ESC] Cancel", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        if (focusPending) {
            APP->event->setSelectedWidget(textField);
            textField->cursor = textField->text.size();
            textField->selection = textField->cursor;
            focusPending = false;
        }
        OpaqueWidget::step();
    }

    // Note: Enter and Escape are handled by the text field's onEnter/onEscape callbacks
    // No need to override onSelectKey - the text field handles keyboard events
};

// OSC Monitor dialog — scrollable log of all incoming OSC messages
struct OSCMonitorDialog : OpaqueWidget {
    OSCMapModule* module = nullptr;
    std::function<void()> onClose = nullptr;
    float scrollOffset = 0.f;  // Scroll position (0 = bottom/newest)

    OSCMonitorDialog() {
        box.size = Vec(420, 360);
    }

    void draw(const DrawArgs& args) override {
        OpaqueWidget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;

            // Background
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 0, box.size.x, box.size.y, 4.0f);
            nvgFillColor(vg, nvgRGB(0x06, 0x06, 0x0a));
            nvgFill(vg);

            // Border — crystal (brand)
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.5f);
            nvgStroke(vg);

            // Corner accents — moon
            nvgStrokeColor(vg, ML_MOON());
            nvgStrokeWidth(vg, 1.0f);
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, 8);
            nvgLineTo(vg, 0, 0);
            nvgLineTo(vg, 8, 0);
            nvgStroke(vg);
            nvgBeginPath(vg);
            nvgMoveTo(vg, box.size.x - 8, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y);
            nvgLineTo(vg, box.size.x, box.size.y - 8);
            nvgStroke(vg);

            // Title — moon
            nvgFillColor(vg, ML_MOON());
            nvgFontSize(vg, 14);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
            nvgText(vg, box.size.x / 2, 8, "OSC MONITOR", nullptr);

            // Connection info
            if (module) {
                std::string info = module->ipAddress + ":" + module->port;
                if (!module->receiving) info += "  [NOT RECEIVING]";
                nvgFillColor(vg, module->receiving ? nvgRGBA(0x30, 0xe5, 0x8c, 0xc0) : nvgRGBA(0xff, 0x40, 0x70, 0xc0));  // jade green / ruby
                nvgFontSize(vg, 10);
                nvgText(vg, box.size.x / 2, 24, info.c_str(), nullptr);
            }

            // Message list area
            float listTop = 38;
            float listBottom = box.size.y - 40;
            float listHeight = listBottom - listTop;
            float lineHeight = 16.f;

            // Clip to list area
            nvgSave(vg);
            nvgScissor(vg, 4, listTop, box.size.x - 8, listHeight);

            if (module) {
                std::lock_guard<std::mutex> lock(module->monitorMutex);
                int count = static_cast<int>(module->monitorLog.size());

                if (count == 0) {
                    nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x55));  // crystal dim
                    nvgFontSize(vg, 12);
                    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    nvgText(vg, box.size.x / 2, listTop + listHeight / 2, "Waiting for OSC messages...", nullptr);
                } else {
                    float totalHeight = count * lineHeight;
                    // Auto-scroll: clamp scroll offset
                    float maxScroll = std::max(0.f, totalHeight - listHeight);
                    scrollOffset = clamp(scrollOffset, 0.f, maxScroll);

                    // Always show newest at bottom — scroll from bottom
                    float startY = listTop + listHeight - totalHeight + scrollOffset;

                    nvgFontSize(vg, 11);
                    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

                    // Layout: address | slider | args value
                    float addrRegionEnd = box.size.x * 0.42f;
                    float sliderX = addrRegionEnd + 4;
                    float sliderW = box.size.x * 0.22f;
                    float argsTextX = sliderX + sliderW + 6;

                    for (int i = 0; i < count; i++) {
                        float y = startY + i * lineHeight + lineHeight / 2;
                        if (y < listTop - lineHeight || y > listBottom + lineHeight) continue;

                        const auto& me = module->monitorLog[i];

                        // Alternate row background
                        if (i % 2 == 0) {
                            nvgBeginPath(vg);
                            nvgRect(vg, 4, y - lineHeight / 2, box.size.x - 16, lineHeight);
                            nvgFillColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x08));  // crystal dim
                            nvgFill(vg);
                        }

                        // Address — crystal (clipped to address region)
                        nvgSave(vg);
                        nvgScissor(vg, 8, y - lineHeight / 2, addrRegionEnd - 10, lineHeight);
                        nvgFillColor(vg, ML_CRYSTAL());
                        nvgText(vg, 10, y, me.address.c_str(), nullptr);
                        nvgRestore(vg);

                        // Mini cyberpunk slider for float values
                        if (me.hasFloat) {
                            float sH = lineHeight - 5;
                            float sY = y - sH / 2;
                            float val = me.firstFloatValue;

                            // Dark track
                            nvgBeginPath(vg);
                            nvgRoundedRect(vg, sliderX, sY, sliderW, sH, 2.0f);
                            nvgFillColor(vg, nvgRGB(0x06, 0x06, 0x0e));
                            nvgFill(vg);

                            // Tick marks
                            nvgStrokeWidth(vg, 0.5f);
                            for (int t = 1; t <= 3; t++) {
                                float tx = sliderX + sliderW * (t / 4.f);
                                nvgBeginPath(vg);
                                nvgMoveTo(vg, tx, sY + 1);
                                nvgLineTo(vg, tx, sY + sH - 1);
                                nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x18));  // crystal dim
                                nvgStroke(vg);
                            }

                            // Fill bar — crystal
                            float fW = sliderW * val;
                            if (fW > 1) {
                                nvgBeginPath(vg);
                                nvgRoundedRect(vg, sliderX, sY, fW, sH, 2.0f);
                                nvgFillColor(vg, ML_CRYSTAL());
                                nvgFill(vg);
                            }

                            // Playhead cursor
                            if (val > 0.01f && val < 0.99f) {
                                float cx = sliderX + fW;
                                nvgBeginPath(vg);
                                nvgMoveTo(vg, cx, sY + 1);
                                nvgLineTo(vg, cx, sY + sH - 1);
                                nvgStrokeColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0xd0));  // moon playhead
                                nvgStrokeWidth(vg, 1.0f);
                                nvgStroke(vg);
                            }

                            // Border
                            nvgBeginPath(vg);
                            nvgRoundedRect(vg, sliderX, sY, sliderW, sH, 2.0f);
                            nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x60));  // crystal dim
                            nvgStrokeWidth(vg, 0.75f);
                            nvgStroke(vg);
                        }

                        // Args value — moon
                        if (!me.args.empty()) {
                            nvgSave(vg);
                            nvgScissor(vg, argsTextX, y - lineHeight / 2, box.size.x - argsTextX - 14, lineHeight);
                            nvgFillColor(vg, ML_MOON());
                            nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                            nvgText(vg, box.size.x - 14, y, me.args.c_str(), nullptr);
                            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
                            nvgRestore(vg);
                        }
                    }
                }
            }

            nvgRestore(vg);

            // Draw scrollbar on right side of list area
            if (module) {
                std::lock_guard<std::mutex> lock(module->monitorMutex);
                int count = static_cast<int>(module->monitorLog.size());
                float totalHeight = count * lineHeight;
                if (totalHeight > listHeight && count > 0) {
                    float maxScroll = totalHeight - listHeight;
                    float scrollbarX = box.size.x - 10;
                    float scrollbarW = 4;

                    // Thumb — outline only
                    float thumbRatio = listHeight / totalHeight;
                    float thumbH = std::max(14.f, listHeight * thumbRatio);
                    float scrollRatio = (maxScroll > 0) ? (scrollOffset / maxScroll) : 0.f;
                    float thumbY = listTop + (1.f - scrollRatio) * (listHeight - thumbH);

                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, scrollbarX + 0.5f, thumbY + 0.5f, scrollbarW - 1, thumbH - 1, (scrollbarW - 1) / 2);
                    nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x40));  // crystal dim
                    nvgStrokeWidth(vg, 0.75f);
                    nvgStroke(vg);

                    // Grip lines
                    float mid = thumbY + thumbH / 2;
                    if (thumbH > 16) {
                        for (int g = -1; g <= 1; g++) {
                            float gy = mid + g * 2.5f;
                            nvgBeginPath(vg);
                            nvgMoveTo(vg, scrollbarX + 1.5f, gy);
                            nvgLineTo(vg, scrollbarX + scrollbarW - 1.5f, gy);
                            nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0x30));  // crystal dim
                            nvgStrokeWidth(vg, 0.5f);
                            nvgStroke(vg);
                        }
                    }
                }
            }

            // Separator above buttons
            nvgBeginPath(vg);
            nvgMoveTo(vg, 10, box.size.y - 38);
            nvgLineTo(vg, box.size.x - 10, box.size.y - 38);
            nvgStrokeColor(vg, nvgRGBA(0xc8, 0xe0, 0xff, 0x30));  // moon dim separator
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            // Clear and Close buttons — centered collectively
            float clrW = 55;
            float closeW = 60;
            float btnGap = 10;
            float totalBtnW = clrW + btnGap + closeW;
            float btnH = 24;
            float groupX = (box.size.x - totalBtnW) / 2;
            float btnY = box.size.y - 32;

            // Clear button (left)
            float clrX = groupX;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, clrX, btnY, clrW, btnH, 3.0f);
            nvgFillColor(vg, nvgRGB(0x1a, 0x08, 0x10));  // dark ruby tint
            nvgFill(vg);
            nvgStrokeColor(vg, ML_RUBY());
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            nvgFillColor(vg, ML_RUBY());
            nvgFontSize(vg, 12);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgText(vg, clrX + clrW / 2, btnY + btnH / 2, "Clear", nullptr);

            // Close button (right)
            float btnX = clrX + clrW + btnGap;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, btnX, btnY, closeW, btnH, 3.0f);
            nvgFillColor(vg, nvgRGB(0x0a, 0x15, 0x18));  // dark crystal tint
            nvgFill(vg);
            nvgStrokeColor(vg, ML_CRYSTAL());
            nvgStrokeWidth(vg, 1.0f);
            nvgStroke(vg);

            nvgFillColor(vg, ML_CRYSTAL());
            nvgText(vg, btnX + closeW / 2, btnY + btnH / 2, "Close", nullptr);
        }
        OpaqueWidget::drawLayer(args, layer);
    }

    void step() override {
        // Center in parent
        if (parent) {
            box.pos = parent->box.size.minus(box.size).div(2);
        }
        OpaqueWidget::step();
    }

    void onButton(const ButtonEvent& e) override {
        e.consume(this);

        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            // Button layout (must match drawLayer)
            float clrW = 55;
            float closeW = 60;
            float btnGap = 10;
            float totalBtnW = clrW + btnGap + closeW;
            float btnH = 24;
            float groupX = (box.size.x - totalBtnW) / 2;
            float btnY = box.size.y - 32;

            // Clear button (left)
            float clrX = groupX;
            if (e.pos.x >= clrX && e.pos.x <= clrX + clrW &&
                e.pos.y >= btnY && e.pos.y <= btnY + btnH) {
                if (module) {
                    std::lock_guard<std::mutex> lock(module->monitorMutex);
                    module->monitorLog.clear();
                }
                scrollOffset = 0.f;
                return;
            }

            // Close button (right)
            float btnX = clrX + clrW + btnGap;
            if (e.pos.x >= btnX && e.pos.x <= btnX + closeW &&
                e.pos.y >= btnY && e.pos.y <= btnY + btnH) {
                if (onClose) onClose();
                return;
            }
        }
    }

    void onHoverScroll(const HoverScrollEvent& e) override {
        scrollOffset -= e.scrollDelta.y;
        if (module) {
            std::lock_guard<std::mutex> lock(module->monitorMutex);
            int count = static_cast<int>(module->monitorLog.size());
            float lineHeight = 16.f;
            float listHeight = box.size.y - 78;  // listBottom - listTop
            float totalHeight = count * lineHeight;
            float maxScroll = std::max(0.f, totalHeight - listHeight);
            scrollOffset = clamp(scrollOffset, 0.f, maxScroll);
        }
        e.consume(this);
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS && e.key == GLFW_KEY_ESCAPE) {
            if (onClose) onClose();
            e.consume(this);
            return;
        }
        OpaqueWidget::onSelectKey(e);
    }
};

// Breadcrumb navigation bar
struct OSCMapBreadcrumbBar : OpaqueWidget {
    OSCMapModule* module = nullptr;

    // Cached breadcrumb segments for hit testing
    struct Segment {
        int folderId;
        std::string name;
        float x;
        float width;
    };
    std::vector<Segment> cachedSegments;
    float upButtonWidth = 0.f;

    void draw(const DrawArgs& args) override {
        Widget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            if (!module) {
                Widget::drawLayer(args, layer);
                return;
            }

            NVGcontext* vg = args.vg;

            // Background
            nvgBeginPath(vg);
            nvgRect(vg, 0, 0, box.size.x, box.size.y);
            NVGcolor bg = ML_BG(); bg.a = 0.85f;
            nvgFillColor(vg, bg); nvgFill(vg);

            // Bottom separator
            NVGcolor sep = ML_MOON(); sep.a = 0.18f;
            nvgBeginPath(vg);
            nvgMoveTo(vg, 0, box.size.y - 0.5f);
            nvgLineTo(vg, box.size.x, box.size.y - 0.5f);
            nvgStrokeColor(vg, sep); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);

            nvgFontSize(vg, 11);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            float textY = box.size.y / 2;

            cachedSegments.clear();

            // UP button
            float x = 4;
            bool atRoot = (module->currentFolderId < 0);

            // Draw UP button
            {
                float btnW = mm2px(8);
                float btnH = box.size.y - 4;
                float btnY = 2;

                nvgBeginPath(vg);
                nvgRoundedRect(vg, x, btnY, btnW, btnH, 2.0f);
                nvgFillColor(vg, nvgRGBA(0x03,0x03,0x0a,0xe0));
                nvgFill(vg);
                NVGcolor bdr = ML_MOON(); bdr.a = atRoot ? 0.14f : 0.32f;
                nvgStrokeColor(vg, bdr); nvgStrokeWidth(vg, 0.8f); nvgStroke(vg);

                NVGcolor upc = ML_CRYSTAL(); upc.a = atRoot ? 0.25f : 0.80f;
                nvgFontSize(vg, 9.f);
                nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                nvgFontBlur(vg, 0.f); nvgFillColor(vg, upc);
                nvgText(vg, x + btnW / 2, textY, "UP", nullptr);

                upButtonWidth = btnW;
                x += btnW + 4;
            }

            nvgFontSize(vg, 11);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

            // Root segment "/"
            {
                nvgFillColor(vg, module->currentFolderId < 0 ? ML_MOON() : ML_CRYSTAL());
                nvgText(vg, x, textY, "/", nullptr);
                float bounds[4];
                nvgTextBounds(vg, x, textY, "/", nullptr, bounds);
                float w = bounds[2] - bounds[0];

                Segment seg;
                seg.folderId = -1;
                seg.name = "/";
                seg.x = x;
                seg.width = w;
                cachedSegments.push_back(seg);
                x += w + 4;
            }

            // Breadcrumb path segments
            auto path = module->getBreadcrumbPath();
            for (size_t i = 0; i < path.size(); i++) {
                // Separator
                NVGcolor sepC = ML_MOON(); sepC.a = 0.40f;
                nvgFillColor(vg, sepC);
                nvgText(vg, x, textY, ">", nullptr);
                float sepBounds[4];
                nvgTextBounds(vg, x, textY, ">", nullptr, sepBounds);
                x += (sepBounds[2] - sepBounds[0]) + 4;

                // Segment name
                nvgFillColor(vg, module->currentFolderId < 0 ? ML_MOON() : ML_CRYSTAL());

                // Clip long names
                std::string displayName = path[i].second;
                if (displayName.length() > 20) {
                    displayName = displayName.substr(0, 18) + "..";
                }

                nvgText(vg, x, textY, displayName.c_str(), nullptr);
                float bounds[4];
                nvgTextBounds(vg, x, textY, displayName.c_str(), nullptr, bounds);
                float w = bounds[2] - bounds[0];

                Segment seg;
                seg.folderId = path[i].first;
                seg.name = displayName;
                seg.x = x;
                seg.width = w;
                cachedSegments.push_back(seg);
                x += w + 4;
            }
        }
        Widget::drawLayer(args, layer);
    }

    void onButton(const ButtonEvent& e) override {
        if (!module) return;

        if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
            // Check UP button click
            float upX = 4;
            float upW = mm2px(8);
            if (e.pos.x >= upX && e.pos.x < upX + upW && e.pos.y >= 2 && e.pos.y < box.size.y - 2) {
                module->navigateUp();
                e.consume(this);
                return;
            }

            // Check breadcrumb segment clicks
            for (const auto& seg : cachedSegments) {
                if (e.pos.x >= seg.x && e.pos.x < seg.x + seg.width) {
                    module->navigateToFolder(seg.folderId);
                    e.consume(this);
                    return;
                }
            }

            e.consume(this);
        }
    }
};

//-----------------------------------------------------------------------------
// Melomap Panel (Lunar Crystal)
//-----------------------------------------------------------------------------

struct MelomapPanel : widget::Widget {
    void draw(const DrawArgs& args) override {
        if (!std::isfinite(box.size.x)||box.size.x<=0.f) return;
        NVGcontext* vg = args.vg;
        const float W = box.size.x, H = box.size.y;

        // 背景
        nvgBeginPath(vg); nvgRect(vg,0,0,W,H);
        nvgFillColor(vg, ML_BG()); nvgFill(vg);

        // ラジアルグロー
        NVGpaint grad = nvgRadialGradient(vg,W*0.5f,H*0.42f,60.f,220.f,
            nvgRGBA(0xc8,0xe0,0xff,0x0a), nvgRGBA(0x03,0x03,0x0a,0x00));
        nvgBeginPath(vg); nvgRect(vg,0,0,W,H);
        nvgFillPaint(vg,grad); nvgFill(vg);

        // 外枠ボーダー
        NVGcolor bd = ML_MOON(); bd.a = 0.30f;
        nvgBeginPath(vg); nvgRect(vg,2.5f,2.5f,W-5.f,H-5.f);
        nvgStrokeColor(vg,bd); nvgStrokeWidth(vg,1.f); nvgStroke(vg);

        // 四隅ブラケット
        const float bl=9.6f, bi=4.8f;
        NVGcolor bGlow=ML_MOON(); bGlow.a=0.35f;
        NVGcolor bSolid=ML_MOON(); bSolid.a=0.90f;
        nvgLineCap(vg,NVG_BUTT);
        auto bracket=[&](float x0,float y0,float x1,float y1,float x2,float y2){
            nvgBeginPath(vg); nvgMoveTo(vg,x0,y0); nvgLineTo(vg,x1,y1); nvgLineTo(vg,x2,y2);
            nvgStrokeColor(vg,bGlow); nvgStrokeWidth(vg,4.8f); nvgStroke(vg);
            nvgBeginPath(vg); nvgMoveTo(vg,x0,y0); nvgLineTo(vg,x1,y1); nvgLineTo(vg,x2,y2);
            nvgStrokeColor(vg,bSolid); nvgStrokeWidth(vg,1.2f); nvgStroke(vg);
        };
        bracket(bi,bi+bl,     bi,bi,     bi+bl,bi);
        bracket(W-bi-bl,bi,   W-bi,bi,   W-bi,bi+bl);
        bracket(bi,H-bi-bl,   bi,H-bi,   bi+bl,H-bi);
        bracket(W-bi-bl,H-bi, W-bi,H-bi, W-bi,H-bi-bl);

        // タイトルセパレーター
        NVGcolor hs = ML_MOON(); hs.a = 0.20f;
        nvgStrokeColor(vg,hs); nvgStrokeWidth(vg,0.5f);
        nvgBeginPath(vg); nvgMoveTo(vg,10.f,37.f); nvgLineTo(vg,W-10.f,37.f); nvgStroke(vg);  // Y_TITLE_SEP=37px (MIYAMELO標準)
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer != 1) return;
        if (!std::isfinite(box.size.x)||box.size.x<=0.f) return;
        NVGcontext* vg = args.vg;
        const float W = box.size.x;

        auto font = APP->window->loadFont(rack::asset::system("res/fonts/ShareTechMono-Regular.ttf"));
        if (!font) return;
        nvgFontFaceId(vg, font->handle);

        // 1. MIYAMELOロゴ（先に描く）
        nvgFontSize(vg, 9.f);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        mlMiyaText(vg, W - 18.f, 13.f, "MIYAMELO");

        // 2. タイトル
        nvgFontSize(vg, 16.f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        mlMoonText(vg, W * 0.5f, 18.f, "MELOMAP");  // Y_TITLE = 18px (MIYAMELO標準)
    }
};

//-----------------------------------------------------------------------------
// Module Widget
//-----------------------------------------------------------------------------

// Forward declaration for breadcrumb bar
struct OSCMapBreadcrumbBar;

// Forward declarations for new dialogs
struct NewFolderDialog;
struct RenameDialog;
struct OSCMonitorDialog;

struct OSCMapWidget : ModuleWidget {
    OSCMapModule* module = nullptr;
    OSCMapTextField* ipField = nullptr;
    OSCMapTextField* portField = nullptr;
    OSCMapTextField* searchField = nullptr;
    OSCMapButton* recvButton = nullptr;
    OSCMapButton* monitorButton = nullptr;
    OSCMapButton* exportButton = nullptr;
    OSCMapButton* loadButton = nullptr;
    OSCMapButton* mapButton = nullptr;
    OSCMapButton* editButton = nullptr;
    UndoRedoButton* undoButton = nullptr;
    UndoRedoButton* redoButton = nullptr;
    OSCMapButton* folderPlusButton = nullptr;
    OSCMapButton* newOscButton = nullptr;
    OSCMapScrollWidget* scrollWidget = nullptr;
    OSCMapBreadcrumbBar* breadcrumbBar = nullptr;
    NewOSCPathDialog* dialog = nullptr;
    EditOSCPathDialog* editDialog = nullptr;
    NewFolderDialog* folderDialog = nullptr;
    RenameDialog* renameDialog = nullptr;
    SuccessDialog* successDialog = nullptr;
    OSCMonitorDialog* monitorDialog = nullptr;
    DialogBackdrop* backdrop = nullptr;
    bool closeSuccessDialog = false;  // Deferred close flag to avoid use-after-free
    bool closeMonitorDialog = false;
    bool prevLeftDownForMapExit = false;  // edge-detect empty-space clicks to auto-exit mapping mode

    OSCMapWidget(OSCMapModule* module) {
        this->module = module;
        setModule(module);

        // ── パネルサイズ設定（28HP × 3U）──────────────────────────────────
        box.size = rack::math::Vec(MLW, MLH);

        // ── Lunar Crystal パネル ──────────────────────────────────────────
        auto* panel = new MelomapPanel();
        panel->box.size = box.size;
        addChild(panel);

        // ── 共通設定 ─────────────────────────────────────────────────────
        const float fieldH = 7.5f;    // フィールド/ボタン高さ(mm)
        const float row1Y  = 16.0f;   // Row 1 上端 Y(mm)
        const float row2Y  = 25.0f;   // Row 2 上端 Y(mm)
        const float LM     = 8.7f;    // 左右マージン (mm) = 33px = MIXER 16 CX[0] 基準

        // ── LED インジケーター — マージン中央 x=LM/2=4.35mm に揃える ──────
        // マージン(8.7mm)の中心 = 4.35mm = 16.4px（コンテンツ開始33pxの半分）
        const float LED_X  = LM - 2.2f;  // 6.5mm = 数字寄り(マージン中央4.35→右へ)
        addChild(createLightCentered<SmallSimpleLight<MlRecvLight>>(
            mm2px(Vec(LED_X, row1Y + fieldH * 0.5f)), module, OSCMapModule::LIGHT_RECV));
        addChild(createLightCentered<SmallSimpleLight<MlMapLight>>(
            mm2px(Vec(LED_X, row2Y + fieldH * 0.5f)), module, OSCMapModule::LIGHT_MAPPING));

        // ── レイアウト基準（ピクセル計算）──────────────────────────────────
        // パネル 420px、左右マージン 33px → コンテンツ 354px (= 420-33×2)
        // 4pxギャップ×6=24px → 各行の要素合計: 330px
        // Row1: IP(72)+Port(38)+RECV(52)+MON(52)+EXP(40)+SAV(38)+LOAD(38)=330px ✓
        // Row2: Search(82)+MAP(46)+NEW(48)+FLDR(48)+EDIT(46)+U(30)+R(30)=330px ✓
        // 全要素が x=33px〜387px に収まり、右マージンも 420-387=33px ✓

        // ── Row 1 ─────────────────────────────────────────────────────────
        {   // IP (72px = 19.1mm)  x=33px
            OSCMapTextField* tf = createWidget<OSCMapTextField>(mm2px(Vec(LM, row1Y)));
            tf->box.size = Vec(72.f, mm2px(fieldH));
            tf->color = nvgRGBA(0x58,0xd8,0xf0,0xdd);  // crystal
            tf->module = module;
            if (module) { tf->target = &module->ipAddress; tf->onChange = [=]() { module->restartReceiver(); }; }
            tf->placeholder = "127.0.0.1";
            addChild(tf); ipField = tf;
        }
        {   // Port (38px = 10.1mm)  x=109px
            OSCMapTextField* tf = createWidget<OSCMapTextField>(Vec(109.f, mm2px(row1Y)));
            tf->box.size = Vec(38.f, mm2px(fieldH));
            tf->color = nvgRGBA(0x58,0xd8,0xf0,0xdd);  // crystal
            tf->module = module;
            if (module) { tf->target = &module->port; tf->onChange = [=]() { module->restartReceiver(); }; }
            tf->placeholder = "9000";
            addChild(tf); portField = tf;
        }
        {   // RECV (52px = 13.8mm)  x=151px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(151.f, mm2px(row1Y)));
            btn->box.size = Vec(52.f, mm2px(fieldH));
            btn->label = "RECV";
            btn->isToggle = true;
            btn->activeColor = nvgRGB(0x00,0xff,0x88);
            if (module) { btn->toggleState = &module->receiving; btn->onClick = [=]() { module->toggleReceiver(); }; }
            addChild(btn); recvButton = btn;
        }
        {   // MON (52px)  x=207px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(207.f, mm2px(row1Y)));
            btn->box.size = Vec(52.f, mm2px(fieldH));
            btn->label = "MON";
            btn->onClick = [=]() { showMonitorDialog(); };
            addChild(btn); monitorButton = btn;
        }
        {   // EXP (60px)  x=263px → end=323px
            // SAV(Save) は紛らわしいため削除。Export が config 保存の正式コマンド。
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(263.f, mm2px(row1Y)));
            btn->box.size = Vec(60.f, mm2px(fieldH));
            btn->label = "EXP";
            btn->onClick = [=]() { showExportDialog(); };
            addChild(btn); exportButton = btn;
        }
        {   // LOAD (60px)  x=327px → end=387px, right margin=420-387=33px ✓
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(327.f, mm2px(row1Y)));
            btn->box.size = Vec(60.f, mm2px(fieldH));
            btn->label = "LOAD";
            btn->onClick = [=]() { showLoadDialog(); };
            addChild(btn); loadButton = btn;
        }

        // ── Row 2 ─────────────────────────────────────────────────────────
        {   // Search (82px)  x=33px
            OSCMapTextField* tf = createWidget<OSCMapTextField>(mm2px(Vec(LM, row2Y)));
            tf->box.size = Vec(82.f, mm2px(fieldH));
            tf->color = nvgRGBA(0x58,0xd8,0xf0,0xdd);
            tf->module = module;
            if (module) tf->target = &module->searchFilter;
            tf->placeholder = "Search...";
            addChild(tf); searchField = tf;
        }
        {   // MAP (46px)  x=119px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(119.f, mm2px(row2Y)));
            btn->box.size = Vec(46.f, mm2px(fieldH));
            btn->label = "MAP";
            btn->isToggle = true;
            if (module) {
                btn->toggleState = &module->mappingMode;
                btn->onClick = [=]() {
                    if (module->mappingMode) module->disableMappingMode();
                    else module->enableMappingMode();
                };
            }
            addChild(btn); mapButton = btn;
        }
        {   // NEW (48px)  x=169px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(169.f, mm2px(row2Y)));
            btn->box.size = Vec(48.f, mm2px(fieldH));
            btn->label = "NEW";
            btn->onClick = [=]() { showNewOSCDialog(); };
            addChild(btn); newOscButton = btn;
        }
        {   // FLDR (48px)  x=221px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(221.f, mm2px(row2Y)));
            btn->box.size = Vec(48.f, mm2px(fieldH));
            btn->label = "FLDR";
            btn->onClick = [=]() { showNewFolderDialog(); };
            addChild(btn); folderPlusButton = btn;
        }
        {   // EDIT (46px)  x=273px
            OSCMapButton* btn = createWidget<OSCMapButton>(Vec(273.f, mm2px(row2Y)));
            btn->box.size = mm2px(Vec(13.f, fieldH));
            btn->label = "EDIT";
            btn->isToggle = true;
            if (module) {
                btn->toggleState = &module->editMode;
                btn->onClick = [=]() {
                    module->editMode = !module->editMode;
                    if (!module->editMode) module->selectedEntries.clear();
                };
            }
            addChild(btn); editButton = btn;
        }
        {   // EDIT の box.size を設定
            editButton->box.size = Vec(46.f, mm2px(fieldH));
        }
        {   // Undo (30px)  x=323px
            UndoRedoButton* ub = createWidget<UndoRedoButton>(Vec(323.f, mm2px(row2Y)));
            ub->box.size = Vec(30.f, mm2px(fieldH));
            ub->mode = UndoRedoButton::UNDO;
            ub->module = module;
            ub->onClick = [=]() { if (module) module->undo(); };
            addChild(ub); undoButton = ub;
        }
        {   // Redo (30px)  x=357px → end=387px, right margin=33px ✓
            UndoRedoButton* rb = createWidget<UndoRedoButton>(Vec(357.f, mm2px(row2Y)));
            rb->box.size = Vec(30.f, mm2px(fieldH));
            rb->mode = UndoRedoButton::REDO;
            rb->module = module;
            rb->onClick = [=]() { if (module) module->redo(); };
            addChild(rb); redoButton = rb;
        }

        // ── Breadcrumb bar ────────────────────────────────────────────────
        {
            // row2Y(25) + fieldH(7.5) + gap(1.5) = 34mm
            // 幅はヘッダー(ボタン列)の右端 387px に合わせる（リストと同幅）
            OSCMapBreadcrumbBar* bb = createWidget<OSCMapBreadcrumbBar>(mm2px(Vec(LM, 34.f)));
            bb->box.size = Vec(387.f - mm2px(LM), mm2px(6.0f));
            bb->module = module;
            addChild(bb); breadcrumbBar = bb;
        }

        // ── Scroll widget ─────────────────────────────────────────────────
        {
            // 34(bb) + 6(bb_h) + 1(gap) = 41mm、h = 100.54 - 41 - 0.5 = 59mm
            // 幅はヘッダー(ボタン列)の右端 387px に合わせる
            OSCMapScrollWidget* sw = createWidget<OSCMapScrollWidget>(mm2px(Vec(LM, 41.f)));
            sw->box.size = Vec(387.f - mm2px(LM), 354.f - mm2px(41.f));  // 下端354px: CPUメーター/下端の黄線を回避
            sw->setModule(module);
            sw->onEditPath = [this](int i) { showEditPathDialog(i); };
            sw->onRenameEntry = [this](int i) { showRenameDialog(i); };
            addChild(sw); scrollWidget = sw;
        }
        // ビジュアル面の土台（common/visual_mode.hpp）。最後に載せて全子ウィジェットの上に描く
        miyamelo::visual::attach(this, miyamelo::visual::UTILITY);
    }

    bool hasOpenDialog() const {
        return dialog || editDialog || folderDialog || renameDialog || successDialog || monitorDialog;
    }

    // Add a full-module backdrop overlay behind a dialog (dims background, click-outside-to-close)
    void addBackdrop() {
        if (backdrop) return;
        backdrop = new DialogBackdrop();
        backdrop->box.pos = Vec(0, 0);
        backdrop->box.size = box.size;
        addChild(backdrop);
    }

    void removeBackdrop() {
        if (backdrop) {
            removeChild(backdrop);
            delete backdrop;
            backdrop = nullptr;
        }
    }

    void showNewOSCDialog() {
        if (hasOpenDialog()) return;

        dialog = new NewOSCPathDialog();
        dialog->module = module;
        dialog->onClose = [=]() {
            removeChild(dialog);
            delete dialog;
            dialog = nullptr;
            removeBackdrop();
        };
        dialog->setup();
        addBackdrop();
        addChild(dialog);
    }

    void showEditPathDialog(int entryIndex) {
        if (hasOpenDialog()) return;
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;

        editDialog = new EditOSCPathDialog();
        editDialog->module = module;
        editDialog->entryIndex = entryIndex;
        editDialog->onClose = [=]() {
            removeChild(editDialog);
            delete editDialog;
            editDialog = nullptr;
            removeBackdrop();
        };
        editDialog->setup(module->entries[entryIndex].path);
        addBackdrop();
        addChild(editDialog);
    }

    void showNewFolderDialog() {
        if (hasOpenDialog()) return;

        folderDialog = new NewFolderDialog();
        folderDialog->module = module;
        folderDialog->onClose = [=]() {
            removeChild(folderDialog);
            delete folderDialog;
            folderDialog = nullptr;
            removeBackdrop();
        };
        folderDialog->setup();
        addBackdrop();
        addChild(folderDialog);
    }

    void showRenameDialog(int entryIndex) {
        if (hasOpenDialog()) return;
        if (!module || entryIndex < 0 || entryIndex >= static_cast<int>(module->entries.size())) return;

        const auto& entry = module->entries[entryIndex];
        bool isFolder = entry.isFolder();
        std::string currentName = isFolder ? entry.folderName : entry.path;

        renameDialog = new RenameDialog();
        renameDialog->module = module;
        renameDialog->entryIndex = entryIndex;
        renameDialog->onClose = [=]() {
            removeChild(renameDialog);
            delete renameDialog;
            renameDialog = nullptr;
            removeBackdrop();
        };
        renameDialog->setup(currentName, isFolder);
        addBackdrop();
        addChild(renameDialog);
    }

    static std::string getDefaultConfigFilename() {
        time_t now = time(nullptr);
        struct tm* lt = localtime(&now);
        char buf[64];
        strftime(buf, sizeof(buf), "%y%m%d-%H%M", lt);
        return std::string(buf) + "_melomap.json";
    }

    void showExportDialog() {
        if (!module) return;

        std::string defaultName = getDefaultConfigFilename();
        char* path = osdialog_file(OSDIALOG_SAVE, NULL, defaultName.c_str(), NULL);
        if (path) {
            module->exportConfig(path);
            free(path);
        }
    }

    void showLoadDialog() {
        if (!module) return;

        osdialog_filters* filters = osdialog_filters_parse("JSON:json");
        char* path = osdialog_file(OSDIALOG_OPEN, NULL, NULL, filters);
        osdialog_filters_free(filters);

        if (path) {
            module->pushUndoSnapshot();
            module->loadConfig(path);
            free(path);
        }
    }

    void showSuccessDialog() {
        if (successDialog) return;  // Already showing

        successDialog = new SuccessDialog();
        successDialog->onClose = [=]() {
            // Defer deletion to step() to avoid use-after-free crash
            closeSuccessDialog = true;
        };
        addBackdrop();
        addChild(successDialog);
    }

    void showMonitorDialog() {
        if (monitorDialog) {
            // Already open — close it (toggle behavior)
            closeMonitorDialog = true;
            return;
        }
        if (hasOpenDialog()) return;

        monitorDialog = new OSCMonitorDialog();
        monitorDialog->module = module;
        if (module) module->monitorActive = true;
        monitorDialog->onClose = [=]() {
            closeMonitorDialog = true;
        };
        addBackdrop();
        addChild(monitorDialog);
    }

    void step() override {
        ModuleWidget::step();

        // 受信の遅延起動（UIスレッド）。
        // 以前は process()（オーディオスレッド）で receiverStartPending を消費して
        // いたが、オーディオデバイス未駆動などでエンジンがアイドルだと process() が
        // 回らず、受信が永久に起動しなかった（RECV が緑にならない）。
        // step() は GUI フレームごとに必ず回るため、ここで一度だけ起動する。
        // start は UI スレッドからのみ（toggleReceiver と同じ）＝ stop との競合なし。
        if (module && module->receiverStartPending) {
            module->receiverStartPending = false;
            INFO("[MELOMAP] widget step: starting receiver, port='%s'", module->port.c_str());
            module->startReceiver();
        }

        // OSC受信パイプラインを UIスレッドで駆動（process() はエンジンアイドルで
        // 止まるため、ここで毎フレーム回す）。
        if (module) {
            module->pumpOSC();
        }

        // Handle deferred monitor dialog close
        if (closeMonitorDialog && monitorDialog) {
            if (module) module->monitorActive = false;
            removeChild(monitorDialog);
            delete monitorDialog;
            monitorDialog = nullptr;
            closeMonitorDialog = false;
            removeBackdrop();
        }

        // Handle deferred success dialog close (to avoid use-after-free in event handling)
        if (closeSuccessDialog && successDialog) {
            removeChild(successDialog);
            delete successDialog;
            successDialog = nullptr;
            closeSuccessDialog = false;
            removeBackdrop();
        }

        // Handle deferred backdrop-click close (user clicked outside a dialog)
        if (backdrop && backdrop->closeRequested) {
            // Close whichever dialog is currently open
            if (dialog) {
                removeChild(dialog);
                delete dialog;
                dialog = nullptr;
            }
            if (editDialog) {
                removeChild(editDialog);
                delete editDialog;
                editDialog = nullptr;
            }
            if (folderDialog) {
                removeChild(folderDialog);
                delete folderDialog;
                folderDialog = nullptr;
            }
            if (renameDialog) {
                removeChild(renameDialog);
                delete renameDialog;
                renameDialog = nullptr;
            }
            if (successDialog) {
                removeChild(successDialog);
                delete successDialog;
                successDialog = nullptr;
                closeSuccessDialog = false;
            }
            if (monitorDialog) {
                if (module) module->monitorActive = false;
                removeChild(monitorDialog);
                delete monitorDialog;
                monitorDialog = nullptr;
                closeMonitorDialog = false;
            }
            removeBackdrop();
        }

        if (!module) return;

        // Process deferred cleanups (runs on UI thread, safe to call engine functions)
        for (size_t i = 0; i < module->entries.size(); i++) {
            if (module->entries[i].needsCleanup) {
                module->clearMapping(static_cast<int>(i));
                module->entries[i].needsCleanup = false;
            }
        }

        // Detect external unmapping (user right-clicked param and selected "Unmap")
        // ParamHandle's moduleId is set to -1 when unmapped externally
        for (size_t i = 0; i < module->entries.size(); i++) {
            if (module->entries[i].isMapped() && module->paramHandles[i]) {
                // Check if the ParamHandle was externally unmapped
                if (module->paramHandles[i]->moduleId < 0) {
                    // Sync our entry state with the ParamHandle state
                    module->entries[i].targetModuleId = -1;
                    module->entries[i].targetParamId = -1;
                }
            }
        }

        if (module->mappingMode) {
            // Is the current touched param a mappable one (on another module)?
            ParamWidget* touchedParam = APP->scene->rack->getTouchedParam();
            ParamQuantity* pq = touchedParam ? touchedParam->getParamQuantity() : nullptr;
            bool paramTouched = (pq && pq->module && pq->module != module);

            // --- auto-exit mapping mode on an empty-space click -------------------
            // A fresh left-press that did NOT land on a mappable parameter cancels
            // mapping mode — UNLESS the click was inside MELOMAP's own UI (selecting a
            // different entry, pressing a button, editing a field, scrolling the list).
            // Clicking parameters keeps the "continuous mapping" behaviour unchanged.
            bool leftDown = (APP->window && APP->window->win)
                && (glfwGetMouseButton(APP->window->win, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
            if (leftDown && !prevLeftDownForMapExit && !paramTouched) {
                widget::Widget* hw = APP->event ? APP->event->getHoveredWidget() : nullptr;
                bool insideSelf = false;
                for (widget::Widget* w = hw; w; w = w->parent) {
                    if (w == this) { insideSelf = true; break; }
                }
                if (!insideSelf) module->disableMappingMode();
            }
            prevLeftDownForMapExit = leftDown;

            // --- continuous mapping (unchanged) ----------------------------------
            if (module->mappingMode && module->selectedEntryIndex >= 0 && paramTouched) {
                module->pushUndoSnapshot();
                module->onParamClicked(pq->module->id, pq->paramId);
                APP->scene->rack->setTouchedParam(nullptr);
            }
        } else {
            // keep the edge tracker current so re-enabling map mode never sees a stale press
            prevLeftDownForMapExit = (APP->window && APP->window->win)
                && (glfwGetMouseButton(APP->window->win, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS);
        }
    }

    void onHoverKey(const HoverKeyEvent& e) override {
        // Undo/Redo keyboard shortcuts (always available, regardless of editMode)
        if (module && e.action == GLFW_PRESS) {
            bool ctrlOnly = (e.mods & RACK_MOD_MASK) == RACK_MOD_CTRL;
            bool ctrlShift = (e.mods & RACK_MOD_MASK) == (RACK_MOD_CTRL | GLFW_MOD_SHIFT);

            // Ctrl+Shift+Z → redo (must check before Ctrl+Z)
            if (ctrlShift && e.key == GLFW_KEY_Z) {
                module->redo();
                e.consume(this);
                return;
            }
            // Ctrl+Z → undo
            if (ctrlOnly && e.key == GLFW_KEY_Z) {
                module->undo();
                e.consume(this);
                return;
            }
            // Ctrl+Y → redo (alternative)
            if (ctrlOnly && e.key == GLFW_KEY_Y) {
                module->redo();
                e.consume(this);
                return;
            }
        }

        // Cmd+C / Cmd+V for copy-paste in edit mode
        if (module && e.action == GLFW_PRESS && (e.mods & RACK_MOD_MASK) == RACK_MOD_CTRL) {
            if (e.key == GLFW_KEY_C && module->editMode && !module->selectedEntries.empty()) {
                module->copySelectedEntries();
                e.consume(this);
                return;
            }
            if (e.key == GLFW_KEY_V && module->editMode && !module->clipboard.empty()) {
                module->pushUndoSnapshot();
                module->pasteEntries();
                e.consume(this);
                return;
            }
            // Ctrl+A for select all in edit mode
            if (e.key == GLFW_KEY_A && module->editMode) {
                module->selectAllVisibleEntries();
                e.consume(this);
                return;
            }
        }

        // Cmd+A for select all on Mac (GLFW_MOD_SUPER)
        if (module && e.action == GLFW_PRESS && (e.mods & GLFW_MOD_SUPER) && e.key == GLFW_KEY_A && module->editMode) {
            module->selectAllVisibleEntries();
            e.consume(this);
            return;
        }

        // Close any open dialog when ESC is pressed anywhere over the module
        if (e.action == GLFW_PRESS && e.key == GLFW_KEY_ESCAPE) {
            if (dialog) {
                if (dialog->onClose) dialog->onClose();
                e.consume(this);
                return;
            }
            if (editDialog) {
                if (editDialog->onClose) editDialog->onClose();
                e.consume(this);
                return;
            }
            if (folderDialog) {
                if (folderDialog->onClose) folderDialog->onClose();
                e.consume(this);
                return;
            }
            if (renameDialog) {
                if (renameDialog->onClose) renameDialog->onClose();
                e.consume(this);
                return;
            }
            if (successDialog) {
                if (successDialog->onClose) successDialog->onClose();
                e.consume(this);
                return;
            }
            if (monitorDialog) {
                if (monitorDialog->onClose) monitorDialog->onClose();
                e.consume(this);
                return;
            }
        }
        ModuleWidget::onHoverKey(e);
    }

    void draw(const DrawArgs& args) override {
        ModuleWidget::draw(args);

        // Draw highlight around target module when hovering over mapped entry
        if (module && module->hoveredMappingModuleId >= 0) {
            // First verify the module still exists in the engine
            if (APP->engine->getModule(module->hoveredMappingModuleId) == nullptr) {
                // Module was deleted - clear the hover state
                module->hoveredMappingModuleId = -1;
                return;
            }
            ModuleWidget* targetWidget = APP->scene->rack->getModule(module->hoveredMappingModuleId);
            if (targetWidget) {
                // Calculate position relative to this widget
                Vec targetPos = targetWidget->box.pos;
                Vec myPos = box.pos;
                Vec relativePos = targetPos.minus(myPos);

                NVGcontext* vg = args.vg;
                nvgSave(vg);

                // Draw highlight rectangle around target module
                nvgBeginPath(vg);
                nvgRect(vg, relativePos.x - 3, relativePos.y - 3,
                        targetWidget->box.size.x + 6, targetWidget->box.size.y + 6);
                nvgStrokeColor(vg, nvgRGBA(0x58, 0xd8, 0xf0, 0xc0));  // crystal highlight
                nvgStrokeWidth(vg, 3.0f);
                nvgStroke(vg);

                nvgRestore(vg);
            }
        }

    }

    void appendContextMenu(Menu* menu) override {
        if (!module) return;

        menu->addChild(new MenuSeparator());
        menu->addChild(createMenuLabel("MELOMAP :: OSC"));

        menu->addChild(createMenuItem("Clear all mappings", "", [=]() {
            module->pushUndoSnapshot();
            for (size_t i = 0; i < module->entries.size(); i++) {
                module->clearMapping(static_cast<int>(i));
            }
        }));

        menu->addChild(createMenuItem("Remove all entries", "", [=]() {
            module->pushUndoSnapshot();
            module->clearAllEntries();
        }));

        // Paste a copied folder into the current level (works even when the
        // level has no plain entries to right-click)
        if (!module->folderClipboard.empty()) {
            std::string lbl = "Paste folder \"" + module->folderClipboardName + "\" (current level)";
            menu->addChild(createMenuItem(lbl, "", [=]() {
                module->pushUndoSnapshot();
                module->pasteFolderInto(module->currentFolderId);
            }));
        }

        // Edit mode selection options
        if (module->editMode) {
            menu->addChild(new MenuSeparator());
            menu->addChild(createMenuItem("Select all in folder", "Cmd/Ctrl+A", [=]() {
                module->selectAllVisibleEntries();
            }));
            menu->addChild(createMenuItem("Unselect all", "", [=]() {
                module->selectedEntries.clear();
            }, module->selectedEntries.empty()));  // Disabled when nothing selected
        }
    }
};

} // namespace MiyaMelo

Model* modelOSCMap = createModel<MiyaMelo::OSCMapModule, MiyaMelo::OSCMapWidget>("OSCMap");
