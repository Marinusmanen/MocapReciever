// MoCapReceiver.cpp
// Windows 11 x64, Visual Studio 2022
// Dependencies: Winsock2, GLFW, GLM, OpenGL, ImGui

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

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp> // experimental
#include <glm/gtx/norm.hpp>       // experimental
#include <glm/gtx/component_wise.hpp> // experimental

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#pragma comment(lib, "ws2_32.lib") // Winsock

// ----------------------------- Types & Globals -----------------------------
struct Bone 
{
	std::string name;
	glm::quat rotation;
};

static std::vector<Bone> g_skeleton;
static std::mutex g_skeletonMutex;
static std::atomic<bool> g_running{ true };
static std::atomic<bool> g_hasReceivedData{ false }; // Voor "waiting" boodschap
static SOCKET g_recvSocket = INVALID_SOCKET;

// ----------------------------- UDP Receive Thread -----------------------------
void UDPLoop(unsigned short port)
{
	WSADATA wsaData;
	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
		std::cerr << "[UDP] WSAStartup failed\n";
		return;
	}

	g_recvSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (g_recvSocket == INVALID_SOCKET) {
		std::cerr << "[UDP] socket() failed\n";
		WSACleanup();
		return;
	}

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons(port);

	if (bind(g_recvSocket, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
		std::cerr << "[UDP] bind() failed: " << WSAGetLastError() << "\n";
		closesocket(g_recvSocket);
		g_recvSocket = INVALID_SOCKET;
		WSACleanup();
		return;
	}

	std::cout << "[UDP] Listening on port " << port << "\n";

	const int BUF_SIZE = 4096;
	char buffer[BUF_SIZE + 1];

	while (g_running.load()) {
		fd_set readfds;
		FD_ZERO(&readfds);
		FD_SET(g_recvSocket, &readfds);

		timeval tv{};
		tv.tv_sec = 0;
		tv.tv_usec = 100 * 1000; // 100ms

		int sel = select(0, &readfds, nullptr, nullptr, &tv);
		if (sel == SOCKET_ERROR) {
			std::cerr << "[UDP] select() error: " << WSAGetLastError() << "\n";
			break;
		}
		else if (sel == 0) continue;

		if (FD_ISSET(g_recvSocket, &readfds)) {
			sockaddr_in sender{};
			int senderLen = sizeof(sender);
			int bytes = recvfrom(g_recvSocket, buffer, BUF_SIZE, 0, (sockaddr*)&sender, &senderLen);
			if (bytes == SOCKET_ERROR) continue;
			if (bytes > 0) {
				buffer[bytes] = '\0';
				std::string msg(buffer);

				// Parse bones
				std::vector<Bone> parsedBones;
				size_t start = 0;
				while (start < msg.size()) {
					size_t sepPipe = msg.find('|', start);
					std::string token;
					if (sepPipe == std::string::npos) {
						token = msg.substr(start);
						start = msg.size();
					}
					else {
						token = msg.substr(start, sepPipe - start);
						start = sepPipe + 1;
					}
					if (token.empty()) continue;

					size_t sepSemi = token.find(';');
					if (sepSemi == std::string::npos) continue;

					std::string name = token.substr(0, sepSemi);
					std::string qstr = token.substr(sepSemi + 1);

					float qx = 0, qy = 0, qz = 0, qw = 1;
					std::replace(qstr.begin(), qstr.end(), ',', ' ');
					std::istringstream iss(qstr);
					if (!(iss >> qx >> qy >> qz >> qw)) continue;

					parsedBones.push_back({ name, glm::quat(qw, qx, qy, qz) });
				}

				{
					std::lock_guard<std::mutex> lock(g_skeletonMutex);
					g_skeleton = std::move(parsedBones);
					g_hasReceivedData.store(true);
				}
			}
		}
	}

	if (g_recvSocket != INVALID_SOCKET) {
		closesocket(g_recvSocket);
		g_recvSocket = INVALID_SOCKET;
	}
	WSACleanup();
	std::cout << "[UDP] Receiver stopped\n";
}

// ----------------------------- OpenGL Skeleton Drawing -----------------------------
void DrawSkeletonOpenGL()
{
	std::lock_guard<std::mutex> lock(g_skeletonMutex);

	if (!g_hasReceivedData.load()) return;

	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glTranslatef(0.0f, 0.0f, -2.5f);

	float baseX = -((float)g_skeleton.size() * 0.15f) / 2.0f;

	glLineWidth(2.0f);
	glBegin(GL_LINES);
	for (const auto& b : g_skeleton) {
		glm::vec3 localDir = glm::vec3(0.0f, 0.35f, 0.0f);
		glm::vec3 worldDir = glm::rotate(b.rotation, localDir);

		std::hash<std::string> hasher;
		size_t h = hasher(b.name);
		float r = ((h >> 0) & 0xFF) / 255.0f;
		float g = ((h >> 8) & 0xFF) / 255.0f;
		float bl = ((h >> 16) & 0xFF) / 255.0f;

		glColor3f(r, g, bl);
		glVertex3f(baseX, 0.0f, 0.0f);
		glVertex3f(baseX + worldDir.x, worldDir.y, worldDir.z);
		baseX += 0.15f;
	}
	glEnd();
}

// ----------------------------- Main -----------------------------
int main()
{
	std::thread udpThread(UDPLoop, 14043);

	if (!glfwInit()) {
		std::cerr << "[GLFW] init failed\n";
		g_running.store(false);
		if (udpThread.joinable()) udpThread.join();
		return -1;
	}

	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
	GLFWwindow* window = glfwCreateWindow(1000, 700, "Mocap Receiver - GLFWindow", nullptr, nullptr);
	if (!window) {
		std::cerr << "[GLFW] create window failed\n";
		glfwTerminate();
		g_running.store(false);
		if (udpThread.joinable()) udpThread.join();
		return -1;
	}

	glfwMakeContextCurrent(window);
	glfwSwapInterval(1); // vsync on

	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glClearColor(0.1f, 0.12f, 0.14f, 1.0f);

	// --------------------- ImGui Setup ---------------------
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO(); (void)io;
	ImGui::StyleColorsDark();

	ImGui_ImplGlfw_InitForOpenGL(window, true);
	ImGui_ImplOpenGL3_Init("#version 130");

	// --------------------- Main Loop ---------------------
	while (!glfwWindowShouldClose(window)) {
		glfwPollEvents();

		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		int w, h;
		glfwGetFramebufferSize(window, &w, &h);
		if (h == 0) h = 1;
		glViewport(0, 0, w, h);

		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		float aspect = (float)w / (float)h;
		float fov = 45.0f;
		float nearp = 0.1f;
		float farp = 100.0f;
		float top = tanf(glm::radians(fov) * 0.5f) * nearp;
		float right = top * aspect;
		glFrustum(-right, right, -top, top, nearp, farp);

		// Skeleton rendering
		DrawSkeletonOpenGL();

		// --------------------- ImGui Overlay ---------------------
		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();

		if (!g_hasReceivedData.load()) {
			ImGui::SetNextWindowPos(ImVec2(10, 10));
			ImGui::Begin("Status", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize);
			ImGui::Text("Waiting for Mocap data...");
			ImGui::End();
		}

		ImGui::Render();
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

		glfwSwapBuffers(window);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	// --------------------- Cleanup ---------------------
	g_running.store(false);
	if (g_recvSocket != INVALID_SOCKET) closesocket(g_recvSocket);
	if (udpThread.joinable()) udpThread.join();

	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplGlfw_Shutdown();
	ImGui::DestroyContext();

	glfwDestroyWindow(window);
	glfwTerminate();

	std::cout << "[Main] Exiting cleanly\n";
	return 0;
}
