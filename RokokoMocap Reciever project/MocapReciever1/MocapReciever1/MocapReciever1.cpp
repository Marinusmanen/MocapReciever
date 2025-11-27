// MocapReceiver.cpp - unified receiver for RAW suit and Rokoko Studio mode
#define WIN32_LEAN_AND_MEAN
#define GLM_ENABLE_EXPERIMENTAL

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 // Windows 7 of hoger
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iostream>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <atomic>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <iomanip>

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

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "opengl32.lib")

using clock_ti = std::chrono::high_resolution_clock;

// default ports
static const unsigned short RAW_PORT = 5000;
static const unsigned short STUDIO_PORT = 14043;

// udp/thread control
static std::atomic<bool> g_running{ false };
static std::atomic<bool> g_directMode{ false }; // true -> raw suit (5000); false -> studio (14043)
static std::atomic<unsigned short> g_listenPort{ STUDIO_PORT };

static SOCKET g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

// smoothing state
static std::vector<glm::quat> g_prevQuats;
static float g_smoothingTau = 0.08f;
static float g_minSlerpAlpha = 0.02f;
static clock_ti::time_point g_lastFrameTime = clock_ti::now();

// forward
static void CommitSkeleton(const std::vector<glm::quat>& quats, const std::vector<glm::vec3>& positions);
static bool TryParseTextBones(const std::string& msg, std::vector<glm::quat>& out);
static bool TryParseJsonLite(const std::string& msg, std::vector<glm::quat>& out);
static bool TryParseRawSuitPacket(const char* data, int bytes, std::vector<glm::quat>& out);

// UDP loop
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

    // reuse address for quick restart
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

            // debug sender
            char addrStr[INET_ADDRSTRLEN] = { 0 };
            inet_ntop(AF_INET, &sender.sin_addr, addrStr, sizeof(addrStr));
            std::cout << "[UDP] packet from " << addrStr << ":" << ntohs(sender.sin_port) << " bytes=" << bytes << "\n";

            std::vector<glm::quat> parsed;
            bool ok = false;

            if (g_directMode.load()) {
                // try raw binary first (suit)
                ok = TryParseRawSuitPacket(buffer.data(), bytes, parsed);
                // still allow text/json fallback
                if (!ok) {
                    std::string s(buffer.data(), bytes);
                    ok = TryParseTextBones(s, parsed) || TryParseJsonLite(s, parsed);
                }
            }
            else {
                // studio/text/json first
                std::string s(buffer.data(), bytes);
                ok = TryParseTextBones(s, parsed) || TryParseJsonLite(s, parsed);
                // fallback to raw
                if (!ok) ok = TryParseRawSuitPacket(buffer.data(), bytes, parsed);
            }

            if (!ok) {
                // safe preview
                std::string preview(buffer.data(), std::min<size_t>(bytes, 120));
                for (char& c : preview) if ((unsigned char)c < 32) c = '.';
                std::cout << "[UDP] Unrecognized payload preview: \"" << preview << "\"\n";
                continue;
            }

            // COMMIT: smoothing, calibration, mapping -> g_skeleton
            std::vector<glm::vec3> positions(parsed.size(), glm::vec3(0.0f)); // tijdelijk alle posities op 0
            CommitSkeleton(parsed, positions);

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

// CommitSkeleton: apply smoothing, calibration offsets, name mapping
static void CommitSkeleton(const std::vector<glm::quat>& quats, const std::vector<glm::vec3>& positions)
{
    if (quats.empty()) return;

    // compute per-frame alpha
    auto now = clock_ti::now();
    std::chrono::duration<float> dt = now - g_lastFrameTime;
    float delta = std::max(1e-4f, dt.count());
    g_lastFrameTime = now;
    float alpha = 1.0f - std::exp(-delta / g_smoothingTau);
    alpha = std::max(alpha, g_minSlerpAlpha);

    // ensure prev quats
    if (g_prevQuats.size() != quats.size()) g_prevQuats = quats;

    // lock skeleton for thread safety
    std::lock_guard<std::mutex> lk(g_skeletonMutex);

    size_t boneCount = std::min<size_t>(19, quats.size()); // only first 19 standard bones
    if (g_skeleton.size() < boneCount) g_skeleton.resize(boneCount);

    for (size_t i = 0; i < boneCount; ++i)
    {
        // smooth rotation
        glm::quat prev = (i < g_prevQuats.size()) ? g_prevQuats[i] : quats[i];
        glm::quat smooth = glm::slerp(prev, quats[i], alpha);
        g_prevQuats[i] = smooth;

        glm::quat final = smooth;
        if (g_isCalibrated.load() && i < g_calibrationOffsets.size())
        {
            final = glm::normalize(smooth * g_calibrationOffsets[i].offset);
        }

        // update skeleton
        g_skeleton[i].rotation = final;
        if (i < positions.size())
        {
            g_skeleton[i].position = positions[i];
        }
        else if (g_skeleton[i].position == glm::vec3(0.0f))
        {
            // fallback: small offset to avoid zero
            g_skeleton[i].position = glm::vec3(0.0f, 0.001f, 0.0f);
        }
    }

    g_hasReceivedData.store(true);

    // send to Unity (non-blocking)
    SendUnityFrame(quats);
}


// Parsers
// text format: "name;qx,qy,qz,qw|name2;..." (qx,qy,qz,qw floats)
static bool TryParseTextBones(const std::string& msg, std::vector<glm::quat>& out)
{
    if (msg.find(';') == std::string::npos) return false;
    out.clear();
    size_t start = 0;
    while (start < msg.size()) {
        size_t sep = msg.find('|', start);
        std::string token = (sep == std::string::npos) ? msg.substr(start) : msg.substr(start, sep - start);
        start = (sep == std::string::npos) ? msg.size() : sep + 1;
        if (token.empty()) continue;
        size_t semi = token.find(';');
        if (semi == std::string::npos) continue;
        std::string qstr = token.substr(semi + 1);
        std::replace(qstr.begin(), qstr.end(), ',', ' ');
        std::istringstream iss(qstr);
        float qx, qy, qz, qw;
        if (!(iss >> qx >> qy >> qz >> qw)) continue;
        glm::quat q = glm::normalize(glm::quat(qw, qx, qy, qz));
        out.push_back(q);
    }
    return !out.empty();
}

// tiny JSON-like float array extractor: finds [...] sequences and groups floats in 4s -> qx,qy,qz,qw
static bool TryParseJsonLite(const std::string& msg, std::vector<glm::quat>& out)
{
    out.clear();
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
            for (size_t i = 0; i + 3 < nums.size(); i += 4) {
                glm::quat qn = glm::normalize(glm::quat(nums[i + 3], nums[i], nums[i + 1], nums[i + 2]));
                out.push_back(qn);
            }
        }
        pos = q + 1;
    }
    return !out.empty();
}

// raw binary suit: sequence of float qx,qy,qz,qw
static bool TryParseRawSuitPacket(const char* data, int bytes, std::vector<glm::quat>& out)
{
    const int quatBytes = 16;
    if (bytes < quatBytes) return false;
    int possible = bytes / quatBytes;
    if (possible < 3) return false; // too few: likely not suit packet
    out.clear();
    out.reserve(possible);
    for (int i = 0; i < possible; ++i) {
        int off = i * quatBytes;
        float qx, qy, qz, qw;
        std::memcpy(&qx, data + off + 0, sizeof(float));
        std::memcpy(&qy, data + off + 4, sizeof(float));
        std::memcpy(&qz, data + off + 8, sizeof(float));
        std::memcpy(&qw, data + off + 12, sizeof(float));
        if (!std::isfinite(qx) || !std::isfinite(qy) || !std::isfinite(qz) || !std::isfinite(qw)) break;
        glm::quat q(qw, qx, qy, qz);
        float len2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
        if (len2 < 1e-6f) q = glm::quat(1, 0, 0, 0);
        else q = glm::normalize(q);
        out.push_back(q);
    }
    if (out.empty()) return false;
    // heuristics: accept if many quats (suit) or common suit counts (e.g. 19)
    if ((int)out.size() >= 10 || (int)out.size() == 19) return true;
    return false;
}

// Calibrate rest pose: store inverse current rotation per bone (so final = source * offset -> identity)
static void CalibrateRestPose()
{
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    if (g_skeleton.empty()) {
        std::cout << "[CALIBRATE] No skeleton to calibrate\n";
        return;
    }

    g_calibrationOffsets.clear();
    g_calibrationOffsets.resize(g_skeleton.size());
    for (size_t i = 0; i < g_skeleton.size(); ++i) {
        glm::quat q = g_skeleton[i].rotation;
        glm::quat inv = glm::inverse(q);
        g_calibrationOffsets[i].offset = inv;
    }
    g_isCalibrated.store(true);
    std::cout << "[CALIBRATE] Rest saved for " << g_skeleton.size() << " bones\n";

    // Notify Unity (simple ASCII packet)
    if (g_udpSock != INVALID_SOCKET) {
        const char* msg = "CALIBRATE";
        sendto(g_udpSock, msg, (int)strlen(msg), 0, (sockaddr*)&g_dest, sizeof(g_dest));
        std::cout << "[UDP->Unity] Sent CALIBRATE message\n";
    }
}

int main()
{
    // start in studio mode by default
    StartUDPThread(STUDIO_PORT, false);

    // init unity streamer (non-blocking send)
    InitUnityStreamer("127.0.0.1", 6000);

    // init GLFW + ImGui
    if (!glfwInit()) { std::cerr << "[GLFW] init failed\n"; StopUDPThread(); return -1; }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
    GLFWwindow* window = glfwCreateWindow(1000, 700, "MoCapReceiver", nullptr, nullptr);
    if (!window) { std::cerr << "[GLFW] create window failed\n"; glfwTerminate(); StopUDPThread(); return -1; }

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

        // Draw skeleton (legacy GL)
        DrawSkeletonHierarchical();

        // ImGui UI
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGui::Begin("Status / Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Listening port: %u", g_listenPort.load());
        bool dm = g_directMode.load();
        if (ImGui::Checkbox("Direct suit mode (raw UDP 5000)", &dm)) {
            StopUDPThread();
            if (dm) StartUDPThread(RAW_PORT, true);
            else StartUDPThread(STUDIO_PORT, false);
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

        // bone data window
        DrawBoneDataWindow();

        // render imgui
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
