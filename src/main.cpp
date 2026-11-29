// main.cpp - TETRA Ringtone Customizer, Dear ImGui + DirectX 11.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>
#include <tchar.h>
#include <mmsystem.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>
#include <filesystem>
#include <fstream>

#include "backend.hpp"

namespace fs = std::filesystem;

// ------------------------------------------------------------- DX11 globals
static ID3D11Device*            g_pd3dDevice = nullptr;
static ID3D11DeviceContext*     g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*          g_pSwapChain = nullptr;
static ID3D11RenderTargetView*  g_mainRenderTargetView = nullptr;

bool CreateDeviceD3D(HWND hWnd);
void CleanupDeviceD3D();
void CreateRenderTarget();
void CleanupRenderTarget();
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
static LRESULT WINAPI WndProc(HWND, UINT, WPARAM, LPARAM);

// ------------------------------------------------------------- app state
struct App {
    Backend*    backend = nullptr;
    std::string baseDir;
    char        dumpPath[1024] = "";
    char        outPath[1024] = "";

    std::mutex  dataMu;                          // guards tones / radio
    std::vector<Tone>            tones;
    std::map<std::string, std::string> picks;   // tone name -> audio file
    RadioInfo   radio;                           // model / release / firmware
    bool        variants = true;                 // also replace version B (-1)
    bool        loaded = false;
    char        filter[64] = "";
    std::string playing;                         // file currently playing

    FontInfo    font;                            // stock UI font of the radio
    std::string fontPick;                        // replacement .ttf (empty = keep)
    FontInfo    fontPickInfo;
    // Fonts to load into ImGui for preview (key -> TTF bytes); drained on the
    // UI thread before each frame.
    std::vector<std::pair<std::string, std::vector<unsigned char>>> fontQueue;

    std::atomic<bool> busy{ false };
    std::mutex  logMu;
    std::vector<std::string> logLines;
    std::string lastOutput;

    void log(const std::string& s) {
        std::lock_guard<std::mutex> lk(logMu);
        logLines.push_back(s);
        if (logLines.size() > 2000) logLines.erase(logLines.begin(), logLines.begin() + 500);
    }
};
static App g_app;

static void runAsync(std::function<void()> fn) {
    if (g_app.busy.exchange(true)) return;
    std::thread([fn]() {
        try { fn(); }
        catch (std::exception& e) { g_app.log(std::string("ERROR: ") + e.what()); }
        g_app.busy = false;
    }).detach();
}

static std::string openFileDialog(HWND owner, const char* filter) {
    char file[1024] = "";
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn)) return file;
    return "";
}

static std::string saveFileDialog(HWND owner, const char* filter,
                                  const std::string& suggested) {
    char file[1024] = "";
    strncpy(file, suggested.c_str(), sizeof(file) - 1);
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof(file);
    ofn.lpstrDefExt = "s19";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameA(&ofn)) return file;
    return "";
}

static std::string exeDir() {
    char buf[MAX_PATH];
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path().string();
}
// Default output path: an "output" folder next to the app.
static std::string defaultOut() {
    return (fs::path(exeDir()) / "output" / "ringtones.s19").string();
}

// ------------------------------------------------------------- playback
// PlaySound(SND_MEMORY|SND_ASYNC) reads the buffer while it plays, so it must
// outlive the call: keep it here until the next play/stop.
static std::vector<unsigned char> g_playBuf;
static ULONGLONG g_playEnd = 0;   // tick when the current sound ends

static void stopSound() {
    PlaySoundA(nullptr, nullptr, 0);
    g_playBuf.clear();
    g_app.playing.clear();
}
static void playStock(const std::string& file, double secs) {
    stopSound();
    g_playBuf = g_app.backend->toneWav(file);
    if (g_playBuf.empty()) return;
    if (PlaySoundA(reinterpret_cast<LPCSTR>(g_playBuf.data()), nullptr,
                   SND_MEMORY | SND_ASYNC | SND_NODEFAULT)) {
        g_app.playing = file;
        g_playEnd = GetTickCount64() + (ULONGLONG)(secs * 1000.0) + 150;
    }
}

// A play/stop button for one stock file, with its length next to it.
static void playButton(const std::string& file, double secs) {
    ImGui::PushID(file.c_str());
    bool on = g_app.playing == file;
    if (ImGui::Button(on ? "Stop" : "Play", ImVec2(50, 0))) {
        if (on) stopSound(); else playStock(file, secs);
    }
    ImGui::PopID();
    ImGui::SameLine();
    ImGui::TextDisabled("%.2f s", secs);
}

static bool matchesFilter(const std::string& name) {
    if (!g_app.filter[0]) return true;
    std::string a = name, b = g_app.filter;
    for (auto& c : a) c = (char)tolower((unsigned char)c);
    for (auto& c : b) c = (char)tolower((unsigned char)c);
    return a.find(b) != std::string::npos;
}

// One page of tones as a table: name, version A, version B, replacement.
static void drawTonePage(HWND hwnd, int group, bool busy) {
    if (!ImGui::BeginTable("tones", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                       ImGuiTableFlags_ScrollY))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Tone", ImGuiTableColumnFlags_WidthFixed, 190);
    ImGui::TableSetupColumn("Version A", ImGuiTableColumnFlags_WidthFixed, 130);
    ImGui::TableSetupColumn("Version B (-1)", ImGuiTableColumnFlags_WidthFixed, 130);
    ImGui::TableSetupColumn("Replacement", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 140);
    ImGui::TableHeadersRow();

    for (auto& t : g_app.tones) {
        if (group >= 0 && t.group != group) continue;
        if (!matchesFilter(t.name)) continue;
        ImGui::PushID(t.name.c_str());
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted(t.name.c_str());
        if (t.base == 0x05000000u) {
            ImGui::SameLine();
            ImGui::TextDisabled("sys");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("System tone partition (0x05000000)");
        }

        ImGui::TableSetColumnIndex(1);
        playButton(t.fileA, t.secA);

        ImGui::TableSetColumnIndex(2);
        if (t.fileB.empty()) ImGui::TextDisabled("none");
        else {
            playButton(t.fileB, t.secB);
            if (t.same) {
                ImGui::SameLine();
                ImGui::TextDisabled("=A");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Identical to version A");
            }
        }

        ImGui::TableSetColumnIndex(3);
        auto it = g_app.picks.find(t.name);
        if (it != g_app.picks.end())
            ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "%s",
                               fs::path(it->second).filename().string().c_str());
        else
            ImGui::TextDisabled("(unchanged)");

        ImGui::TableSetColumnIndex(4);
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("Replace...", ImVec2(80, 0))) {
            std::string p = openFileDialog(hwnd,
                "Audio\0*.mp3;*.wav;*.ogg;*.m4a;*.flac;*.aac;*.opus\0All files\0*.*\0");
            if (!p.empty()) g_app.picks[t.name] = p;
        }
        if (it != g_app.picks.end()) {
            ImGui::SameLine();
            if (ImGui::Button("X", ImVec2(30, 0))) g_app.picks.erase(t.name);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the stock tone");
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndTable();
}

// ------------------------------------------------------------- font page
static std::map<std::string, ImFont*> g_previewFonts;   // key -> loaded font

// Load queued fonts into the atlas. Must run outside NewFrame()/Render().
static void loadQueuedFonts() {
    std::vector<std::pair<std::string, std::vector<unsigned char>>> q;
    {
        std::lock_guard<std::mutex> lk(g_app.dataMu);
        q.swap(g_app.fontQueue);
    }
    for (auto& kv : q) {
        if (kv.second.empty()) continue;
        void* mem = IM_ALLOC(kv.second.size());          // the atlas takes ownership
        memcpy(mem, kv.second.data(), kv.second.size());
        ImFontConfig cfg;
        snprintf(cfg.Name, sizeof(cfg.Name), "%s", kv.first.c_str());
        ImFont* f = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(mem, (int)kv.second.size(),
                                                              24.0f, &cfg);
        g_previewFonts[kv.first] = f;
    }
}

static void fontSample(const std::string& key) {
    auto it = g_previewFonts.find(key);
    if (it == g_previewFonts.end() || !it->second) {
        ImGui::TextDisabled("(preview loading...)");
        return;
    }
    ImGui::BeginChild(("prev" + key).c_str(), ImVec2(0, 118), true);
    ImGui::PushFont(it->second, 24.0f);
    ImGui::TextUnformatted("ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789");
    ImGui::TextUnformatted("abcdefghijklmnopqrstuvwxyz  .,:;!?()-+/");
    ImGui::TextUnformatted(u8"Éé Èè Àà Çç Ëë Üü Öö ß €   Group 1  12:45");
    ImGui::PopFont();
    ImGui::EndChild();
}

static void drawFontPage(HWND hwnd, bool busy) {
    if (!g_app.font.present) {
        ImGui::TextDisabled("This flash report has no font pack at 0x2B000000.");
        return;
    }
    ImGui::TextWrapped("The radio draws its whole interface with this one TrueType font "
                       "(resource pack 0x2B000000, unsigned).");
    ImGui::Spacing();
    ImGui::Text("Stock font:  %s %s", g_app.font.family.c_str(), g_app.font.style.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("  %.1f KB", g_app.font.size / 1024.0);
    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Export .ttf...")) {
        std::string p = saveFileDialog(hwnd, "TrueType font (.ttf)\0*.ttf\0", "radio_font.ttf");
        if (!p.empty()) {
            try { g_app.backend->exportFont(p); g_app.log("Exported stock font -> " + p); }
            catch (std::exception& e) { g_app.log(std::string("ERROR: ") + e.what()); }
        }
    }
    ImGui::EndDisabled();
    fontSample("stock");

    ImGui::Spacing();
    ImGui::Text("Replacement:");
    ImGui::SameLine();
    if (g_app.fontPick.empty()) ImGui::TextDisabled("(unchanged)");
    else ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "%s  -  %s %s  (%.1f KB)",
                            fs::path(g_app.fontPick).filename().string().c_str(),
                            g_app.fontPickInfo.family.c_str(), g_app.fontPickInfo.style.c_str(),
                            g_app.fontPickInfo.size / 1024.0);
    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Choose .ttf...")) {
        std::string p = openFileDialog(hwnd, "TrueType font (.ttf)\0*.ttf\0All files\0*.*\0");
        if (!p.empty()) {
            try {
                FontInfo fi;
                g_app.backend->checkFont(p, &fi);
                std::ifstream f(p, std::ios::binary);
                std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)),
                                                 std::istreambuf_iterator<char>());
                g_app.fontPick = p;
                g_app.fontPickInfo = fi;
                g_app.fontQueue.push_back({ "pick:" + p, bytes });   // dataMu is held
                g_app.log("Font picked: " + fi.family + " " + fi.style);
            } catch (std::exception& e) {
                g_app.log(std::string("ERROR: font rejected: ") + e.what());
            }
        }
    }
    if (!g_app.fontPick.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("X")) g_app.fontPick.clear();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the stock font");
    }
    ImGui::EndDisabled();
    if (!g_app.fontPick.empty()) {
        fontSample("pick:" + g_app.fontPick);
        if (g_app.fontPickInfo.size > 2 * g_app.font.size)
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f),
                "This font is %.0fx the size of the stock one. Much larger fonts are untested.",
                (double)g_app.fontPickInfo.size / g_app.font.size);
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Untested on a radio: pick a font that covers the characters you use "
                        "(accents, symbols), with similar proportions - text that is wider or "
                        "taller may be cut off. Only TrueType (.ttf with glyf outlines) is "
                        "accepted. Use a font whose licence lets you embed it.");
}

// ------------------------------------------------------------- UI
static void DrawUI(HWND hwnd) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("TETRA Ringtone Customizer", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoBringToFrontOnFocus);

    bool busy = g_app.busy.load();

    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                       "FRITES");
    ImGui::SameLine();
    ImGui::TextDisabled("- Flash Ringtone Injector for TETRA Embedded Sounds");
    ImGui::Separator();

    // --- flash dump row ---
    ImGui::Text("Full flash read / report (.s19):");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-120);
    ImGui::InputText("##dump", g_app.dumpPath, sizeof(g_app.dumpPath));
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(100, 0)) && !busy) {
        std::string p = openFileDialog(hwnd,
            "Flash read / report (.s19)\0*.s19\0All files\0*.*\0");
        if (!p.empty()) strncpy(g_app.dumpPath, p.c_str(), sizeof(g_app.dumpPath) - 1);
    }
    ImGui::TextDisabled("A full flash read/report from the radio (CPS/Depot) or any "
                        "complete .s19 dump. Needs all partitions.");

    ImGui::Spacing();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Load tones from dump", ImVec2(220, 0))) {
        std::string dump = g_app.dumpPath;
        stopSound();
        runAsync([dump]() {
            std::string miss;
            if (!g_app.backend->ffmpegOk(miss)) { g_app.log("ERROR: missing " + miss); return; }
            g_app.log("Reading flash report...");
            RadioInfo info = g_app.backend->readRadioInfo(dump);
            auto t = g_app.backend->listTones(dump);
            FontInfo font = g_app.backend->readFont(dump);
            std::vector<unsigned char> stockTtf = g_app.backend->stockFont();
            {
                std::lock_guard<std::mutex> lk(g_app.dataMu);
                g_app.radio = info;
                g_app.tones = t;
                g_app.font = font;
                g_app.fontPick.clear();
                if (font.present)
                    g_app.fontQueue.push_back({ "stock", stockTtf });
                g_app.picks.clear();
                g_app.lastOutput.clear();
                g_app.loaded = true;
            }
            if (!info.model.empty())
                g_app.log("Radio: " + info.model);
            if (!info.firmware.empty() || !info.release.empty())
                g_app.log("Firmware: " + info.firmware +
                          (info.release.empty() ? "" : "  (" + info.release + ")"));
            g_app.log("Loaded " + std::to_string(t.size()) + " tones.");
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("Replace both version A and B (-1)", &g_app.variants);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Most tones exist twice: Name.wav and an alternate Name-1.wav.\n"
                          "The radio may play either, so by default both get your audio.");

    ImGui::Spacing();

    if (GetTickCount64() > g_playEnd && !g_app.playing.empty()) g_app.playing.clear();

    std::unique_lock<std::mutex> dataLock(g_app.dataMu);
    if (g_app.loaded) {
        if (!g_app.radio.model.empty() || !g_app.radio.firmware.empty()) {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "Radio:  %s",
                g_app.radio.model.empty() ? "(unknown)" : g_app.radio.model.c_str());
            if (!g_app.radio.firmware.empty() || !g_app.radio.release.empty()) {
                std::string fw = g_app.radio.firmware;
                if (!g_app.radio.release.empty())
                    fw += (fw.empty() ? "" : "  ") + ("(" + g_app.radio.release + ")");
                ImGui::SameLine();
                ImGui::TextDisabled("    Firmware:  %s", fw.c_str());
            }
            ImGui::Spacing();
        }
        // --- filter + one page (tab) per tone group ---
        ImGui::Text("Filter:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(240);
        ImGui::InputTextWithHint("##filter", "name, e.g. DTMF or Alert",
                                 g_app.filter, sizeof(g_app.filter));
        ImGui::SameLine();
        ImGui::TextDisabled("  %d tones, %d to replace%s",
                            (int)g_app.tones.size(), (int)g_app.picks.size(),
                            g_app.fontPick.empty() ? "" : ", + font");

        // Leave room below for the output row, build button and log.
        float footer = ImGui::GetFrameHeightWithSpacing() * 2 + 32 + 190;
        ImGui::BeginChild("pages", ImVec2(0, -footer), false);
        if (ImGui::BeginTabBar("groups")) {
            const auto& groups = toneGroups();
            for (int g = 0; g < (int)groups.size(); ++g) {
                int n = 0, picked = 0;
                for (auto& t : g_app.tones)
                    if (t.group == g && matchesFilter(t.name)) {
                        ++n;
                        if (g_app.picks.count(t.name)) ++picked;
                    }
                if (n == 0) continue;
                std::string label = groups[g] + " (" + std::to_string(n) + ")";
                if (picked) label += " *";
                label += "###g" + std::to_string(g);
                if (ImGui::BeginTabItem(label.c_str())) {
                    if (g == 0)
                        ImGui::TextDisabled("The ring tones you pick in the radio's menu.");
                    else if (g == 1)
                        ImGui::TextDisabled("Feedback beeps when you change the volume.");
                    else if (g == 7)
                        ImGui::TextDisabled("Includes PowerUp, the power-on beep (stock ~0.1 s). "
                                            "System tones are short: long clips are untested.");
                    else
                        ImGui::TextDisabled("System tones (0x05000000). Keep replacements short, "
                                            "like the stock ones.");
                    drawTonePage(hwnd, g, busy);
                    ImGui::EndTabItem();
                }
            }
            if (g_app.font.present) {
                std::string label = std::string("Font") + (g_app.fontPick.empty() ? "" : " *") +
                                    "###font";
                if (ImGui::BeginTabItem(label.c_str())) {
                    drawFontPage(hwnd, busy);
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();

        // Output path (editable; default is <dump folder>\output\ringtones.s19)
        if (g_app.outPath[0] == '\0') {
            std::string d = defaultOut();
            strncpy(g_app.outPath, d.c_str(), sizeof(g_app.outPath) - 1);
        }
        ImGui::Text("Output .s19:");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-120);
        ImGui::InputText("##out", g_app.outPath, sizeof(g_app.outPath));
        ImGui::SameLine();
        if (ImGui::Button("Save as...", ImVec2(100, 0)) && !busy) {
            std::string p = saveFileDialog(hwnd,
                "S-record (.s19)\0*.s19\0All files\0*.*\0", g_app.outPath);
            if (!p.empty()) strncpy(g_app.outPath, p.c_str(), sizeof(g_app.outPath) - 1);
        }

        ImGui::Spacing();
        ImGui::BeginDisabled(busy || (g_app.picks.empty() && g_app.fontPick.empty()));
        if (ImGui::Button("Build .s19", ImVec2(200, 32))) {
            std::string dump = g_app.dumpPath;
            std::string outp = g_app.outPath;
            std::map<std::string, std::string> rep;   // file -> audio
            for (auto& t : g_app.tones) {
                auto it = g_app.picks.find(t.name);
                if (it == g_app.picks.end()) continue;
                rep[t.fileA] = it->second;
                if (g_app.variants && !t.fileB.empty()) rep[t.fileB] = it->second;
            }
            std::string fontPath = g_app.fontPick;
            runAsync([dump, outp, rep, fontPath]() {
                std::string out = outp.empty() ? defaultOut() : outp;
                std::error_code ec;
                fs::create_directories(fs::path(out).parent_path(), ec);
                g_app.log("Building -> " + out);
                std::string r = g_app.backend->ringBuild(dump, rep, out, fontPath);
                g_app.lastOutput = r;
                g_app.log("\nDONE -> " + r);
            });
        }
        ImGui::EndDisabled();
        if (!g_app.lastOutput.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f),
                               "Saved. Flash it to the radio.");
        }
    }
    dataLock.unlock();

    if (busy) { ImGui::SameLine(); ImGui::Text("  working..."); }

    // --- log pane ---
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("Log");
    ImGui::BeginChild("log", ImVec2(0, 0), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    {
        std::lock_guard<std::mutex> lk(g_app.logMu);
        for (auto& line : g_app.logLines)
            ImGui::TextUnformatted(line.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f)
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    ImGui::End();
}

// ------------------------------------------------------------- main
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    g_app.baseDir = exeDir();
    static Backend backend(g_app.baseDir, [](const std::string& s) { g_app.log(s); });
    g_app.backend = &backend;
    { std::string od = defaultOut();
      strncpy(g_app.outPath, od.c_str(), sizeof(g_app.outPath) - 1); }
    g_app.log("FRITES ready (Ready to cook).");
    g_app.log("ffmpeg: " + backend.ffmpeg);
    g_app.log("Default output: " + defaultOut());

    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0, 0, GetModuleHandle(nullptr),
                       nullptr, nullptr, nullptr, nullptr, L"TetraCustomizer", nullptr };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"FRITES - TETRA Ringtone Flasher",
                              WS_OVERLAPPEDWINDOW, 100, 100, 1040, 800,
                              nullptr, nullptr, wc.hInstance, nullptr);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.FrameRounding = 4.0f; st.GrabRounding = 4.0f; st.WindowRounding = 0.0f;
    st.FramePadding = ImVec2(8, 5); st.ItemSpacing = ImVec2(8, 7);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        loadQueuedFonts();
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        DrawUI(hwnd);

        ImGui::Render();
        const float clear[4] = { 0.09f, 0.09f, 0.11f, 1.0f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);
    }

    stopSound();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

// ------------------------------------------------------------- DX11 plumbing
bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0; sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT flags = 0;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    if (D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &fl,
            &g_pd3dDeviceContext) != S_OK)
        return false;
    CreateRenderTarget();
    return true;
}
void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}
void CreateRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) { g_pd3dDevice->CreateRenderTargetView(back, nullptr, &g_mainRenderTargetView); back->Release(); }
}
void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE:
        if (g_pd3dDevice != nullptr && wParam != SIZE_MINIMIZED) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam),
                                        DXGI_FORMAT_UNKNOWN, 0);
            CreateRenderTarget();
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, msg, wParam, lParam);
}
