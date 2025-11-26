// MoCapReceiver.cpp
#define WIN32_LEAN_AND_MEAN
#define GLM_ENABLE_EXPERIMENTAL
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iostream>
#include <thread>
#include <mutex>
#include <atomic>
#include <vector>
#include <string>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/norm.hpp> // voor dot / length2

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

// -------------------- Globals --------------------
static const unsigned short RAW_PORT = 5000;
static const unsigned short STUDIO_PORT = 14043;

static std::atomic<bool> g_running{ false };
static std::atomic<bool> g_directMode{ false };
static std::atomic<unsigned short> g_listenPort{ STUDIO_PORT };

static SOCKET g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

// smoothing
static std::vector<glm::quat> g_prevQuats;
static float g_smoothingTau = 0.08f;
static float g_minAlpha = 0.02f;
static clock_ti::time_point g_lastTime = clock_ti::now();

// -------------------- UDP Listener --------------------
static void UDPLoop(unsigned short port) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { std::cerr << "WSAStartup failed\n"; return; }

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) { std::cerr << "socket() failed\n"; WSACleanup(); return; }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        std::cerr << "bind failed: " << WSAGetLastError() << "\n";
        closesocket(sock); WSACleanup(); return;
    }

    g_recvSocket = sock;
    std::cout << "[UDP] Listening on port " << port << "\n";

    const int BUF_SIZE = 8192;
    std::vector<char> buffer(BUF_SIZE);

    while (g_running.load()) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);
        timeval tv{ 0,200000 }; // 200ms
        int sel = select((int)sock + 1, &readfds, nullptr, nullptr, &tv);
        if (sel == SOCKET_ERROR) { std::cerr << "select error\n"; break; }
        if (sel == 0) continue;

        if (FD_ISSET(sock, &readfds)) {
            sockaddr_in sender{};
            int senderLen = sizeof(sender);
            int bytes = recvfrom(sock, buffer.data(), (int)buffer.size(), 0, (sockaddr*)&sender, &senderLen);
            if (bytes <= 0) continue;

            // parse packet
            std::vector<glm::quat> quats;
            if (g_directMode.load()) {
                // raw suit binary first
                int count = bytes / 16;
                quats.reserve(count);
                for (int i = 0; i < count; ++i) {
                    float q[4];
                    memcpy(q, buffer.data() + i * 16, sizeof(float) * 4);
                    glm::quat quat(q[3], q[0], q[1], q[2]);
                    if (glm::dot(quat, quat) < 1e-6f) quat = glm::quat(1, 0, 0, 0);
                    else quat = glm::normalize(quat);
                    quats.push_back(quat);
                }
            }
            else {
                // studio mode: text or json
                std::string msg(buffer.data(), bytes);
                size_t start = 0;
                while (start < msg.size()) {
                    size_t sep = msg.find('|', start);
                    std::string token = (sep == std::string::npos) ? msg.substr(start) : msg.substr(start, sep - start);
                    start = (sep == std::string::npos) ? msg.size() : sep + 1;
                    size_t semi = token.find(';'); if (semi == std::string::npos) continue;
                    std::string qstr = token.substr(semi + 1); std::replace(qstr.begin(), qstr.end(), ',', ' ');
                    std::istringstream iss(qstr); float x, y, z, w; if (!(iss >> x >> y >> z >> w)) continue;
                    quats.push_back(glm::normalize(glm::quat(w, x, y, z)));
                }
            }

            // apply smoothing
            auto now = clock_ti::now();
            float dt = std::max(1e-4f, std::chrono::duration<float>(now - g_lastTime).count());
            g_lastTime = now;
            float alpha = 1.0f - exp(-dt / g_smoothingTau);
            alpha = std::max(alpha, g_minAlpha);

            {
                std::lock_guard<std::mutex> lk(g_skeletonMutex);
                if (g_prevQuats.size() != quats.size()) g_prevQuats = quats;
                if (g_skeleton.size() != quats.size()) g_skeleton.resize(quats.size());
                for (size_t i = 0; i < quats.size(); ++i) {
                    glm::quat smooth = glm::slerp(g_prevQuats[i], quats[i], alpha);
                    g_prevQuats[i] = smooth;

                    glm::quat final = smooth;
                    if (g_isCalibrated.load() && i < g_calibrationOffsets.size()) {
                        final = smooth * g_calibrationOffsets[i].offset;
                        final = glm::normalize(final);
                    }

                    g_skeleton[i].rotation = final;
                    if (g_skeleton[i].name.empty()) g_skeleton[i].name = "bone_" + std::to_string(i);
                }
                g_hasReceivedData.store(true);
            }
        }
    }

    closesocket(sock);
    g_recvSocket = INVALID_SOCKET;
    WSACleanup();
    std::cout << "[UDP] UDP thread finished\n";
}

static void StartUDPThread(unsigned short port, bool directMode) {
    if (g_running.load()) return;
    g_directMode.store(directMode);
    g_listenPort.store(port);
    g_running.store(true);
    g_udpThread = std::thread(UDPLoop, port);
}

static void StopUDPThread() {
    if (!g_running.load()) return;
    g_running.store(false);
    if (g_recvSocket != INVALID_SOCKET) closesocket(g_recvSocket);
    if (g_udpThread.joinable()) g_udpThread.join();
}

// -------------------- Calibration --------------------
static void CalibrateRestPose() {
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    if (g_skeleton.empty()) { std::cout << "[CALIBRATE] No skeleton\n"; return; }
    g_calibrationOffsets.resize(g_skeleton.size());
    for (size_t i = 0; i < g_skeleton.size(); ++i) {
        g_calibrationOffsets[i].offset = glm::inverse(g_skeleton[i].rotation);
    }
    g_isCalibrated.store(true);
    std::cout << "[CALIBRATE] Saved rest pose\n";

    // send to Unity
    const char* msg = "CALIBRATE";
    sendto(g_udpSock, msg, (int)strlen(msg), 0, (sockaddr*)&g_dest, sizeof(g_dest));
    std::cout << "[UDP->Unity] Sent CALIBRATE\n";
}

// -------------------- Main --------------------
int main() {
    StartUDPThread(STUDIO_PORT, false);
    InitUnityStreamer("127.0.0.1", 6000);

    if (!glfwInit()) { std::cerr << "GLFW init failed\n"; StopUDPThread(); return -1; }

    GLFWwindow* window = glfwCreateWindow(1000, 700, "MoCapReceiver", nullptr, nullptr);
    if (!window) { std::cerr << "Window failed\n"; glfwTerminate(); StopUDPThread(); return -1; }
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
        glMatrixMode(GL_PROJECTION); glLoadIdentity();
        float aspect = (float)w / (float)h;
        float top = tanf(glm::radians(45.0f) * 0.5f) * 0.1f;
        float right = top * aspect;
        glFrustum(-right, right, -top, top, 0.1f, 100.f);

        DrawSkeletonHierarchical();

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGui::Begin("Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Port: %u", g_listenPort.load());
        bool dm = g_directMode.load();
        if (ImGui::Checkbox("Direct suit mode", &dm)) {
            StopUDPThread();
            if (dm) StartUDPThread(RAW_PORT, true);
            else StartUDPThread(STUDIO_PORT, false);
        }
        if (ImGui::Button("Restart UDP")) { StopUDPThread(); StartUDPThread(g_directMode.load() ? RAW_PORT : STUDIO_PORT, g_directMode.load()); }
        if (ImGui::Button("Calibrate T-Pose")) CalibrateRestPose();
        if (ImGui::Button("Clear Calibration")) { g_calibrationOffsets.clear(); g_isCalibrated.store(false); std::cout << "Calibration cleared\n"; }
        ImGui::SliderFloat("Smoothing Tau", &g_smoothingTau, 0.005f, 0.5f, "%.3f");
        ImGui::Text("Data received: %s", g_hasReceivedData.load() ? "YES" : "NO");
        ImGui::Text("Mode: %s", g_directMode.load() ? "Raw Suit" : "Studio");
        ImGui::End();

        DrawBoneDataWindow();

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
