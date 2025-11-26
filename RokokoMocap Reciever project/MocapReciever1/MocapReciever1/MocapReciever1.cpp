// MoCapReceiver.cpp (main)
// Build: link with ws2_32, opengl32, glfw, imgui, glm
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iostream>
#include <string>
#include <thread>
#include <mutex>
#include <vector>
#include <atomic>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <iomanip>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include "MoCapData.h"
#include "SkeletonDrawer.h"
#include "UDPStreamer.h"
#include "TextRenderer.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "opengl32.lib")

using clock_ti = std::chrono::high_resolution_clock;

// default ports
static const unsigned short RAW_PORT = 5000;
static const unsigned short STUDIO_PORT = 14043; // your existing studio port

// global thread control
static std::atomic<bool> g_running{ false };
static std::atomic<bool> g_directMode{ false }; // false -> Studio port, true -> raw suit port
static std::atomic<unsigned short> g_listenPort{ STUDIO_PORT };

static SOCKET g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

// smoothing / mapping
static std::vector<int> g_indexMap;
static float g_smoothingTau = 0.08f;
static float g_minSlerpAlpha = 0.02f;
static std::vector<glm::quat> g_prevQuats;
static clock_ti::time_point g_lastFrameTime = clock_ti::now();

// default 19 bone names
static const char* g_defaultBoneNames19[] = {
    "pelvis","spine_lower","spine_mid","spine_upper","neck","head",
    "left_shoulder","left_upper_arm","left_lower_arm","left_hand",
    "right_shoulder","right_upper_arm","right_lower_arm","right_hand",
    "left_upper_leg","left_lower_leg","left_foot",
    "right_upper_leg","right_lower_leg"
};

// Forward declarations
static void CommitSkeleton(const std::vector<glm::quat>& quats);
static bool TryParseTextBones(const std::string& msg);
static bool TryParseJsonLite(const std::string& msg);
static bool TryParseRawSuitPacket(const char* data, int bytes);

// UDP loop: listens on g_listenPort
static void UDPLoop(unsigned short port)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[UDP] WSAStartup failed\n";
        return;
    }

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        std::cerr << "[UDP] socket() failed\n";
        WSACleanup();
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        std::cerr << "[UDP] bind failed: " << WSAGetLastError() << " on port " << port << "\n";
        closesocket(sock);
        WSACleanup();
        return;
    }

    g_recvSocket = sock;
    std::cout << "[UDP] Listening on port " << port << (g_directMode.load() ? " (Raw)" : " (Studio)") << "\n";

    const int BUF_SIZE = 8192;
    std::vector<char> buffer(BUF_SIZE);

    while (g_running.load()) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);
        timeval tv{ 0, 200000 }; // 200ms
        int sel = select((int)sock + 1, &readfds, nullptr, nullptr, &tv);
        if (sel == SOCKET_ERROR) {
            std::cerr << "[UDP] select error: " << WSAGetLastError() << "\n";
            break;
        }
        if (sel == 0) continue;

        if (FD_ISSET(sock, &readfds)) {
            sockaddr_in sender{};
            int senderLen = sizeof(sender);
            int bytes = recvfrom(sock, buffer.data(), (int)buffer.size(), 0, (sockaddr*)&sender, &senderLen);
            if (bytes == SOCKET_ERROR) {
                int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK) continue;
                std::cerr << "[UDP] recvfrom error: " << e << "\n";
                continue;
            }
            if (bytes <= 0) continue;

            // debug
            char addrStr[INET_ADDRSTRLEN] = { 0 };
            inet_ntop(AF_INET, &sender.sin_addr, addrStr, sizeof(addrStr));
            std::cout << "[UDP] packet from " << addrStr << ":" << ntohs(sender.sin_port) << " bytes=" << bytes << "\n";

            bool parsed = false;
            // try parsing based on mode: if raw-mode we first try raw binary quats
            if (g_directMode.load()) {
                parsed = TryParseRawSuitPacket(buffer.data(), bytes) || TryParseTextBones(std::string(buffer.data(), bytes)) || TryParseJsonLite(std::string(buffer.data(), bytes));
            }
            else {
                parsed = TryParseTextBones(std::string(buffer.data(), bytes)) || TryParseJsonLite(std::string(buffer.data(), bytes)) || TryParseRawSuitPacket(buffer.data(), bytes);
            }

            if (!parsed) {
                // print safe preview
                std::string preview(buffer.data(), std::min<size_t>(bytes, 120));
                for (char& c : preview) if ((unsigned char)c < 32) c = '.';
                std::cout << "[UDP] Unrecognized payload preview: \"" << preview << "\"\n";
            }
        }
    }

    closesocket(sock);
    g_recvSocket = INVALID_SOCKET;
    WSACleanup();
    std::cout << "[UDP] UDP thread finished\n";
}

static void StartUDPThread(unsigned short port, bool directMode)
{
    if (g_running.load()) return;
    g_directMode.store(directMode);
    g_listenPort.store(port);
    g_running.store(true);
    g_udpThread = std::thread(UDPLoop, port);
}

static void StopUDPThread()
{
    if (!g_running.load()) return;
    g_running.store(false);
    if (g_recvSocket != INVALID_SOCKET) {
        closesocket(g_recvSocket);
        g_recvSocket = INVALID_SOCKET;
    }
    if (g_udpThread.joinable()) g_udpThread.join();
}

// CommitSkeleton with smoothing, calibration and name mapping
static void CommitSkeleton(const std::vector<glm::quat>& quats)
{
    if (quats.empty()) return;

    // lazy init map
    if (g_indexMap.empty()) {
        g_indexMap.resize(quats.size());
        for (size_t i = 0; i < quats.size(); ++i) g_indexMap[i] = (int)i;
    }

    // smoothing alpha
    auto now = clock_ti::now();
    std::chrono::duration<float> dt = now - g_lastFrameTime;
    float delta = std::max(1e-4f, dt.count());
    g_lastFrameTime = now;
    float alpha = 1.0f - std::exp(-delta / g_smoothingTau);
    alpha = std::max(alpha, g_minSlerpAlpha);

    if (g_prevQuats.size() != quats.size()) g_prevQuats = quats;

    std::vector<Bone> out;
    out.reserve(quats.size());
    for (size_t src = 0; src < quats.size(); ++src) {
        int dst = (src < g_indexMap.size()) ? g_indexMap[src] : (int)src;
        if (dst < 0) continue;

        glm::quat prev = (src < g_prevQuats.size()) ? g_prevQuats[src] : quats[src];
        glm::quat smooth = glm::slerp(prev, quats[src], alpha);
        g_prevQuats[src] = smooth;

        glm::quat final = smooth;
        if (g_isCalibrated.load() && src < g_calibrationOffsets.size()) {
            final = smooth * g_calibrationOffsets[src].asQuat();
            final = glm::normalize(final);
        }

        Bone b;
        if ((size_t)dst < (sizeof(g_defaultBoneNames19) / sizeof(g_defaultBoneNames19[0])))
            b.name = g_defaultBoneNames19[dst];
        else b.name = std::string("bone_") + std::to_string(dst);

        b.setRotation(final);
        out.push_back(b);
    }

    {
        std::lock_guard<std::mutex> lk(g_skeletonMutex);
        g_skeleton = std::move(out);
        g_hasReceivedData.store(true);
    }
}

// Parsers
// TryParseTextBones: expects tokens "name;qx,qy,qz,qw|name2;..."
static bool TryParseTextBones(const std::string& msg)
{
    if (msg.find(';') == std::string::npos) return false;
    std::vector<glm::quat> parsed;
    size_t start = 0;
    while (start < msg.size()) {
        size_t sepPipe = msg.find('|', start);
        std::string token;
        if (sepPipe == std::string::npos) { token = msg.substr(start); start = msg.size(); }
        else { token = msg.substr(start, sepPipe - start); start = sepPipe + 1; }
        if (token.empty()) continue;
        size_t sepSemi = token.find(';');
        if (sepSemi == std::string::npos) continue;
        std::string qstr = token.substr(sepSemi + 1);
        std::replace(qstr.begin(), qstr.end(), ',', ' ');
        std::istringstream iss(qstr);
        float qx = 0, qy = 0, qz = 0, qw = 1;
        if (!(iss >> qx >> qy >> qz >> qw)) continue;
        parsed.push_back(glm::quat(qw, qx, qy, qz));
    }
    if (!parsed.empty()) { CommitSkeleton(parsed); return true; }
    return false;
}

// TryParseJsonLite: find sequences [...] and interpret floats in groups of 4 as qx,qy,qz,qw
static bool TryParseJsonLite(const std::string& msg)
{
    std::vector<glm::quat> parsed;
    size_t pos = 0;
    while (true) {
        size_t p = msg.find('[', pos);
        if (p == std::string::npos) break;
        size_t q = msg.find(']', p + 1);
        if (q == std::string::npos) break;
        std::string inner = msg.substr(p + 1, q - p - 1);
        std::istringstream iss(inner);
        std::vector<float> nums;
        float v;
        while (iss >> v) {
            nums.push_back(v);
            if (iss.peek() == ',') iss.get();
        }
        if (nums.size() >= 4) {
            for (size_t i = 0; i + 3 < nums.size(); i += 4)
                parsed.push_back(glm::quat(nums[i + 3], nums[i], nums[i + 1], nums[i + 2]));
        }
        pos = q + 1;
    }
    if (!parsed.empty()) { CommitSkeleton(parsed); return true; }
    return false;
}

// raw binary suit packet: stream of 4 floats per quat (qx,qy,qz,qw)
static bool TryParseRawSuitPacket(const char* data, int bytes)
{
    const int quatBytes = 16;
    if (bytes < quatBytes) return false;
    int possible = bytes / quatBytes;
    if (possible < 3) return false;
    std::vector<glm::quat> parsed;
    parsed.reserve(possible);
    for (int i = 0; i < possible; ++i) {
        int off = i * quatBytes;
        float qx, qy, qz, qw;
        std::memcpy(&qx, data + off + 0, sizeof(float));
        std::memcpy(&qy, data + off + 4, sizeof(float));
        std::memcpy(&qz, data + off + 8, sizeof(float));
        std::memcpy(&qw, data + off + 12, sizeof(float));
        if (!std::isfinite(qx) || !std::isfinite(qy) || !std::isfinite(qz) || !std::isfinite(qw)) break;
        glm::quat q(qw, qx, qy, qz);
        if (glm::length2(q) < 1e-6f) q = glm::quat(1, 0, 0, 0);
        else q = glm::normalize(q);
        parsed.push_back(q);
    }
    if (parsed.empty()) return false;
    if ((int)parsed.size() >= 10 || (int)parsed.size() == 19) {
        CommitSkeleton(parsed);
        return true;
    }
    return false;
}

// calibration helper: store inverse(current) as offset so applying (current * offset) -> identity
static void CalibrateRestPose()
{
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    if (g_skeleton.empty()) { std::cout << "[CALIBRATE] No skeleton to calibrate\n"; return; }

    g_calibrationOffsets.clear();
    g_calibrationOffsets.resize(g_skeleton.size());

    for (size_t i = 0; i < g_skeleton.size(); ++i) {
        glm::quat q = g_skeleton[i].rotation();
        glm::quat inv = glm::inverse(q);
        g_calibrationOffsets[i].setFromQuat(inv);
    }

    g_isCalibrated.store(true);
    std::cout << "[CALIBRATE] Rest saved for " << g_skeleton.size() << " bones\n";

    // ---- NIEUW: stuur "CALIBRATE" naar Unity via UDP ----
    const char* msg = "CALIBRATE";
    sendto(g_udpSock, msg, (int)strlen(msg), 0, (sockaddr*)&g_dest, sizeof(g_dest));
    std::cout << "[UDP->Unity] Sent CALIBRATE message\n";
}

int main()
{
    // start UDP listener in studio mode by default
    StartUDPThread(STUDIO_PORT, false);

    // init unity streamer
    InitUnityStreamer("127.0.0.1", 6000);

    if (!glfwInit()) { std::cerr << "[GLFW] init failed\n"; StopUDPThread(); return -1; }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
    GLFWwindow* window = glfwCreateWindow(1000, 700, "MoCapReceiver", nullptr, nullptr);
    if (!window) { std::cerr << "[GLFW] window failed\n"; glfwTerminate(); StopUDPThread(); return -1; }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearColor(0.1f, 0.12f, 0.14f, 1.0f);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    ImGui::StyleColorsDark();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    TextRenderer overlay; overlay.SetWaitingMessage(true);

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        int w, h; glfwGetFramebufferSize(window, &w, &h); if (h == 0) h = 1;
        glViewport(0, 0, w, h);

        // projection
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        float aspect = (float)w / (float)h;
        float fov = 45.0f;
        float nearp = 0.1f, farp = 100.f;
        float top = tanf(glm::radians(fov) * 0.5f) * nearp;
        float right = top * aspect;
        glFrustum(-right, right, -top, top, nearp, farp);

        // 1) Draw skeleton (legacy GL) first
        DrawSkeletonHierarchical();

        // 2) ImGui begin
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGui::Begin("Status / Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Listening port: %u", g_listenPort.load());
        bool dm = g_directMode.load();
        if (ImGui::Checkbox("Direct suit mode (raw UDP 5000)", &dm)) {
            // toggle thread
            StopUDPThread();
            if (dm) { StartUDPThread(RAW_PORT, true); }
            else { StartUDPThread(STUDIO_PORT, false); }
        }
        if (ImGui::Button("Restart UDP Listener")) {
            StopUDPThread();
            if (g_directMode.load()) StartUDPThread(RAW_PORT, true);
            else StartUDPThread(STUDIO_PORT, false);
        }

        if (ImGui::Button("Calibrate (T-Pose)")) CalibrateRestPose();
        ImGui::SameLine();
        if (ImGui::Button("Clear Calibration")) { g_calibrationOffsets.clear(); g_isCalibrated.store(false); std::cout << "[CALIBRATE] cleared\n"; }

        ImGui::SliderFloat("Smoothing Tau (s)", &g_smoothingTau, 0.005f, 0.5f, "%.3f");
        ImGui::Text("Has received data: %s", g_hasReceivedData.load() ? "YES" : "NO");
        ImGui::Text("Mode: %s", g_directMode.load() ? "Raw Suit" : "Studio");
        ImGui::End();

        // overlay small
        overlay.Draw();

        // bone debugger window
        DrawBoneDataWindow();

        // render ImGui
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        glfwSwapBuffers(window);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    StopUDPThread();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();

    glfwDestroyWindow(window);
    glfwTerminate();

    ShutdownUnityStreamer();
    std::cout << "[Main] Exiting cleanly\n";
    return 0;
}
