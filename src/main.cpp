// main.cpp - TETRA Ringtone Customizer, Dear ImGui + DirectX 11.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>
#include <tchar.h>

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

    std::vector<RingSlot>        slots;
    std::map<std::string, std::string> picks;   // slotName -> audio file
    RadioInfo   radio;                           // model / release / firmware
    bool        variants = true;                 // also replace -1 loud variant
    bool        loaded = false;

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
    if (ImGui::Button("Load ring tones from dump", ImVec2(220, 0))) {
        std::string dump = g_app.dumpPath;
        runAsync([dump]() {
            std::string miss;
            if (!g_app.backend->ffmpegOk(miss)) { g_app.log("ERROR: missing " + miss); return; }
            g_app.log("Reading flash report...");
            RadioInfo info = g_app.backend->readRadioInfo(dump);
            auto s = g_app.backend->listRingtones(dump);
            g_app.radio = info;
            g_app.slots = s;
            g_app.loaded = true;
            if (!info.model.empty())
                g_app.log("Radio: " + info.model);
            if (!info.firmware.empty() || !info.release.empty())
                g_app.log("Firmware: " + info.firmware +
                          (info.release.empty() ? "" : "  (" + info.release + ")"));
            g_app.log("Loaded " + std::to_string(s.size()) + " ring tone slots.");
        });
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("Replace both normal + loud (-1) versions", &g_app.variants);

    ImGui::Spacing();

    // --- ring tone slots ---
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
        if (ImGui::BeginTable("slots", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
            ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, 110);
            ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 90);
            ImGui::TableSetupColumn("Replacement", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110);
            ImGui::TableHeadersRow();

            for (auto& slot : g_app.slots) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(slot.name.c_str());
                ImGui::TableSetColumnIndex(1);
                if (slot.size >= 0) ImGui::Text("%.1f KB", slot.size / 1024.0);
                else ImGui::TextDisabled("absent");
                ImGui::TableSetColumnIndex(2);
                auto it = g_app.picks.find(slot.name);
                if (it != g_app.picks.end())
                    ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f), "%s",
                                       fs::path(it->second).filename().string().c_str());
                else
                    ImGui::TextDisabled("(unchanged)");
                ImGui::TableSetColumnIndex(3);
                ImGui::PushID(slot.name.c_str());
                ImGui::BeginDisabled(busy);
                if (ImGui::Button("Replace...", ImVec2(100, 0))) {
                    std::string p = openFileDialog(hwnd,
                        "Audio\0*.mp3;*.wav;*.ogg;*.m4a;*.flac;*.aac;*.opus\0All files\0*.*\0");
                    if (!p.empty()) g_app.picks[slot.name] = p;
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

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
        ImGui::BeginDisabled(busy || g_app.picks.empty());
        if (ImGui::Button("Build ringtones.s19", ImVec2(200, 32))) {
            std::string dump = g_app.dumpPath;
            std::string outp = g_app.outPath;
            bool variants = g_app.variants;
            auto picks = g_app.picks;
            runAsync([dump, outp, variants, picks]() {
                std::map<std::string, std::string> rep;
                for (auto& kv : picks) {
                    rep[kv.first] = kv.second;
                    if (variants) {
                        std::string v = kv.first;
                        auto dot = v.rfind(".wav");
                        if (dot != std::string::npos) v = v.substr(0, dot) + "-1.wav";
                        rep[v] = kv.second;
                    }
                }
                std::string out = outp.empty() ? defaultOut() : outp;
                std::error_code ec;
                fs::create_directories(fs::path(out).parent_path(), ec);
                g_app.log("Building -> " + out);
                std::string r = g_app.backend->ringBuild(dump, rep, out);
                g_app.lastOutput = r;
                g_app.log("\nDONE -> " + r);
            });
        }
        ImGui::EndDisabled();
        if (!g_app.lastOutput.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1.0f),
                               "Saved. Flash it, then pick that ring tone on the radio.");
        }
    }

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
                              WS_OVERLAPPEDWINDOW, 100, 100, 880, 640,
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
