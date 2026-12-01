// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// llmtap desktop app: Dear ImGui + GLFW + OpenGL 3.
//   llmtap [--port 8788] [session.jsonl]
//   llmtap --version
//   llmtap --demo                       start with synthetic calls (try the UI without an agent)
//   llmtap --demo --screenshot out.png  render the demo, save a PNG and exit (used for docs and CI)
#include "ui.h"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#include <GLFW/glfw3.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<std::string> g_dropped;

std::string config_dir() {
#ifdef _WIN32
    const char* base = std::getenv("APPDATA");
    return base ? (std::filesystem::path(base) / "llmtap").string() : ".";
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    if (xdg && *xdg) return (std::filesystem::path(xdg) / "llmtap").string();
    return home ? (std::filesystem::path(home) / ".config" / "llmtap").string() : ".";
#endif
}

// Minimal PNG writer (stored deflate blocks): enough for screenshots, no extra dependency.
uint32_t crc32(const unsigned char* d, size_t n, uint32_t c = 0) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            table[i] = v;
        }
        init = true;
    }
    c = ~c;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

bool write_png(const std::string& path, int w, int h, const std::vector<unsigned char>& rgba_bottom_up) {
    std::vector<unsigned char> raw;
    raw.reserve(static_cast<size_t>(h) * (w * 4 + 1));
    for (int y = h - 1; y >= 0; --y) {  // OpenGL rows are bottom-up
        raw.push_back(0);
        raw.insert(raw.end(), rgba_bottom_up.begin() + static_cast<size_t>(y) * w * 4, rgba_bottom_up.begin() + static_cast<size_t>(y + 1) * w * 4);
    }
    std::vector<unsigned char> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (unsigned char c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    for (size_t pos = 0; pos < raw.size() || pos == 0;) {
        const size_t len = std::min<size_t>(65535, raw.size() - pos);
        const bool last = pos + len >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(len & 0xFF); z.push_back((len >> 8) & 0xFF);
        z.push_back(~len & 0xFF); z.push_back((~len >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + len);
        pos += len;
        if (last) break;
    }
    const uint32_t adler = (b << 16) | a;
    for (int s = 24; s >= 0; s -= 8) z.push_back((adler >> s) & 0xFF);

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    auto be32 = [&](uint32_t v) { unsigned char c[4] = {static_cast<unsigned char>(v >> 24), static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v)}; out.write(reinterpret_cast<char*>(c), 4); };
    auto chunk = [&](const char* type, const std::vector<unsigned char>& data) {
        be32(static_cast<uint32_t>(data.size()));
        std::vector<unsigned char> td(type, type + 4);
        td.insert(td.end(), data.begin(), data.end());
        out.write(reinterpret_cast<const char*>(td.data()), td.size());
        be32(crc32(td.data(), td.size()));
    };
    const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    out.write(reinterpret_cast<const char*>(sig), 8);
    std::vector<unsigned char> ihdr = {static_cast<unsigned char>(w >> 24), static_cast<unsigned char>(w >> 16), static_cast<unsigned char>(w >> 8), static_cast<unsigned char>(w),
                                       static_cast<unsigned char>(h >> 24), static_cast<unsigned char>(h >> 16), static_cast<unsigned char>(h >> 8), static_cast<unsigned char>(h),
                                       8, 6, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    return static_cast<bool>(out);
}

const char* first_existing(std::initializer_list<const char*> paths) {
    for (const char* p : paths)
        if (std::filesystem::exists(p)) return p;
    return nullptr;
}

void apply_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0;
    s.FrameRounding = 4;
    s.TabRounding = 4;
    s.ScrollbarRounding = 6;
    s.ItemSpacing = ImVec2(8, 6);
    s.FramePadding = ImVec2(8, 4);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.09f, 0.10f, 0.12f, 1.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.13f, 0.16f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.16f, 0.20f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.20f, 0.32f, 0.50f, 0.55f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.24f, 0.38f, 0.60f, 0.70f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.26f, 0.42f, 0.66f, 0.90f);
    c[ImGuiCol_Button] = ImVec4(0.18f, 0.24f, 0.34f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.24f, 0.34f, 0.50f, 1.0f);
    c[ImGuiCol_Tab] = ImVec4(0.14f, 0.16f, 0.20f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.22f, 0.32f, 0.48f, 1.0f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
}

}  // namespace

int main(int argc, char** argv) {
    llmtap::ProxyConfig cfg;
    std::string open_path, screenshot, tab;
    bool demo = false;
    double shot_delay = 0;  // seconds to wait before the screenshot (lets live traffic arrive)
    int width = 1440, height = 860;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--version") {
            std::printf("llmtap %s\nCopyright (c) 2026 %s - MIT License\n%s\n", LLMTAP_VERSION, LLMTAP_AUTHOR, LLMTAP_HOMEPAGE);
            return 0;
        }
        else if (a == "--port" && i + 1 < argc) cfg.port = std::atoi(argv[++i]);
        else if (a == "--demo") demo = true;
        else if (a == "--screenshot" && i + 1 < argc) screenshot = argv[++i];
        else if (a == "--tab" && i + 1 < argc) tab = argv[++i];
        else if (a == "--screenshot-delay" && i + 1 < argc) shot_delay = std::atof(argv[++i]);
        else if (a == "--size" && i + 1 < argc) std::sscanf(argv[++i], "%dx%d", &width, &height);
        else if (a == "--anthropic" && i + 1 < argc) cfg.upstreams.anthropic = argv[++i];
        else if (a == "--openai" && i + 1 < argc) cfg.upstreams.openai = argv[++i];
        else if (a == "--gemini" && i + 1 < argc) cfg.upstreams.gemini = argv[++i];
        else if (!a.empty() && a[0] != '-') open_path = a;
    }

    if (!glfwInit()) { std::fprintf(stderr, "llmtap: could not initialize GLFW\n"); return 1; }
#ifdef __APPLE__
    const char* glsl = "#version 150";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#else
    const char* glsl = "#version 130";
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#endif
    if (!screenshot.empty()) glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);
    else glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    GLFWwindow* window = glfwCreateWindow(width, height, "llmtap " LLMTAP_VERSION " - see what your AI agents send", nullptr, nullptr);
    if (!window) { std::fprintf(stderr, "llmtap: could not create an OpenGL 3 window\n"); glfwTerminate(); return 1; }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetDropCallback(window, [](GLFWwindow*, int n, const char** paths) {
        for (int i = 0; i < n; ++i) g_dropped.emplace_back(paths[i]);
    });

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    static std::string ini = (std::filesystem::path(config_dir()) / "imgui.ini").string();
    std::error_code ec;
    std::filesystem::create_directories(config_dir(), ec);
    io.IniFilename = screenshot.empty() ? ini.c_str() : nullptr;
    apply_theme();

    float scale = 1.0f;
    if (screenshot.empty()) {
        float sx = 1, sy = 1;
        glfwGetWindowContentScale(window, &sx, &sy);
        scale = sx > 0 ? sx : 1.0f;
    }
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleDpi = scale;
    ImGui::GetStyle().FontSizeBase = 16.0f;

    llmtap::UiFonts fonts;
    if (const char* ui = first_existing({"C:/Windows/Fonts/segoeui.ttf", "/System/Library/Fonts/Supplemental/Arial.ttf",
                                         "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf"}))
        fonts.ui = io.Fonts->AddFontFromFileTTF(ui, 16.0f);
    if (!fonts.ui) fonts.ui = io.Fonts->AddFontDefault();
    if (const char* mono = first_existing({"C:/Windows/Fonts/consola.ttf", "/System/Library/Fonts/Menlo.ttc",
                                           "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/TTF/DejaVuSansMono.ttf"}))
        fonts.mono = io.Fonts->AddFontFromFileTTF(mono, 15.0f);

    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init(glsl);

    llmtap::Store store;
    llmtap::PriceTable prices;
    const std::string prices_path = (std::filesystem::path(config_dir()) / "prices.json").string();
    std::string price_error;
    prices.load_file(prices_path, price_error);

    llmtap::App app(store, prices, cfg, prices_path);
    app.start_proxy();
    if (!tab.empty()) app.set_initial_tab(tab);
    if (demo) app.load_demo_data();
    if (!open_path.empty()) app.open_file(open_path);

    int frames = 0;
    while (!glfwWindowShouldClose(window)) {
        if (screenshot.empty()) glfwWaitEventsTimeout(app.wants_redraw() ? 0.0 : 0.25);
        else glfwPollEvents();
        for (const auto& p : g_dropped) app.open_file(p);
        g_dropped.clear();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        app.frame(fonts);
        ImGui::Render();
        int fw, fh;
        glfwGetFramebufferSize(window, &fw, &fh);
        glViewport(0, 0, fw, fh);
        glClearColor(0.09f, 0.10f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        if (!screenshot.empty() && ++frames >= 6 && glfwGetTime() >= shot_delay) {  // let layout, fonts (and traffic) settle
            std::vector<unsigned char> px(static_cast<size_t>(fw) * fh * 4);
            glReadBuffer(GL_BACK);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            const bool ok = write_png(screenshot, fw, fh, px);
            std::printf("%s %s (%dx%d)\n", ok ? "saved" : "FAILED to save", screenshot.c_str(), fw, fh);
            glfwSetWindowShouldClose(window, GLFW_TRUE);
            if (!ok) return 1;
        }
        glfwSwapBuffers(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
