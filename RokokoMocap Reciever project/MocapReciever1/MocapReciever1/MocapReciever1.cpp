// MoCapReceiver.cpp
#define WIN32_LEAN_AND_MEAN

// Winsock2 before windows.h is best-practice to avoid winsock.h conflicts.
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
#include <cstring> // memcpy
#include <cmath>   // isfinite

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/norm.hpp>

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include "MoCapData.h"
#include "SkeletonDrawer.h"

#pragma comment(lib, "ws2_32.lib") // Winsock

// Globals local to this module
static std::atomic<bool> g_running{ false };
static std::atomic<bool> g_directMode{ false };
static std::atomic<unsigned short> g_listenPort{ 14043 };

static SOCKET g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

static const char* g_defaultBoneNames19[] = {
	"pelvis", "spine_lower", "spine_mid", "spine_upper", "neck",
	"head",
	"left_shoulder", "left_upper_arm", "left_lower_arm", "left_hand",
	"right_shoulder", "right_upper_arm", "right_lower_arm", "right_hand",
	"left_upper_leg", "left_lower_leg", "left_foot",
	"right_upper_leg", "right_lower_leg"
};

static void CommitSkeleton(const std::vector<glm::quat>& quats) {
	std::vector<Bone> out;
	out.reserve(quats.size());
	for (size_t i = 0; i < quats.size(); ++i) {
		std::string name = (i < (sizeof(g_defaultBoneNames19) / sizeof(g_defaultBoneNames19[0]))) ? g_defaultBoneNames19[i] : ("bone_" + std::to_string(i));
		out.push_back({ name, quats[i] });
	}
	{
		std::lock_guard<std::mutex> lock(g_skeletonMutex);
		g_skeleton = std::move(out);
		g_hasReceivedData.store(true);
	}
}

static bool TryParseTextBones(const std::string& msg) {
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

static bool TryParseJsonLite(const std::string& msg) {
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

static bool TryParseRawSuitPacket(const char* data, int bytes) {
	const int quatBytes = 16;
	if (bytes < quatBytes) return false;
	int possibleQuats = bytes / quatBytes;
	if (possibleQuats < 3) return false;
	std::vector<glm::quat> quats; quats.reserve(possibleQuats);
	for (int i = 0; i < possibleQuats; ++i) {
		int offset = i * quatBytes;
		float qx = 0, qy = 0, qz = 0, qw = 1;
		std::memcpy(&qx, data + offset + 0, sizeof(float));
		std::memcpy(&qy, data + offset + 4, sizeof(float));
		std::memcpy(&qz, data + offset + 8, sizeof(float));
		std::memcpy(&qw, data + offset + 12, sizeof(float));
		if (!std::isfinite(qx) || !std::isfinite(qy) || !std::isfinite(qz) || !std::isfinite(qw)) break;
		glm::quat q(qw, qx, qy, qz);
		if (glm::length2(q) < 1e-6f) q = glm::quat(1, 0, 0, 0);
		else q = glm::normalize(q);
		quats.push_back(q);
	}
	if (quats.empty()) return false;
	if ((int)quats.size() >= 10 || (int)quats.size() == 19) { CommitSkeleton(quats); return true; }
	return false;
}

static void UDPLoopMultiMode(unsigned short port)
{
	WSADATA wsaData;
	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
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
		std::cerr << "[UDP] bind() failed: " << WSAGetLastError() << " on port " << port << "\n";
		closesocket(sock);
		WSACleanup();
		return;
	}

	g_recvSocket = sock;
	std::cout << "[UDP] Listening on port " << port << (g_directMode.load() ? " (Direct Suit mode)" : " (Studio mode)") << "\n";

	const int BUF_SIZE = 8192;
	std::vector<char> buffer(BUF_SIZE);

	while (g_running.load()) {
		fd_set readfds;
		FD_ZERO(&readfds);
		FD_SET(sock, &readfds);

		timeval tv{};
		tv.tv_sec = 0;
		tv.tv_usec = 200000; // 200ms

		// nfds should be (sock + 1) on Windows too; cast to int
		int sel = select((int)sock + 1, &readfds, nullptr, nullptr, &tv);
		if (sel == SOCKET_ERROR) {
			std::cerr << "[UDP] select error: " << WSAGetLastError() << "\n";
			break;
		}
		else if (sel == 0) {
			continue;
		}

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

			std::string msg(buffer.data(), bytes);
			bool parsed = false;

			if (!g_directMode.load()) {
				parsed = TryParseTextBones(msg) || TryParseJsonLite(msg);
			}
			else {
				parsed = TryParseRawSuitPacket(buffer.data(), bytes) || TryParseTextBones(msg) || TryParseJsonLite(msg);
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
	g_udpThread = std::thread(UDPLoopMultiMode, port);
}

static void StopUDPThread() {
	if (!g_running.load()) return;
	g_running.store(false);
	if (g_recvSocket != INVALID_SOCKET) {
		closesocket(g_recvSocket);
		g_recvSocket = INVALID_SOCKET;
	}
	if (g_udpThread.joinable()) g_udpThread.join();
}

// Small calibration util
void CalibrateSkeleton() {
	std::lock_guard<std::mutex> lk(g_skeletonMutex);
	if (g_skeleton.empty()) return;
	g_calibrationOffsets.clear();
	g_calibrationOffsets.resize(g_skeleton.size());
	for (size_t i = 0; i < g_skeleton.size(); ++i)
		g_calibrationOffsets[i] = glm::inverse(g_skeleton[i].rotation);
	g_isCalibrated.store(true);
	std::cout << "[CALIBRATION] saved offsets for " << g_skeleton.size() << " bones\n";
}

int main()
{
	StartUDPThread(14043, false);

	if (!glfwInit()) {
		std::cerr << "[GLFW] init failed\n";
		StopUDPThread();
		return -1;
	}

	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
	GLFWwindow* window = glfwCreateWindow(1000, 700, "MoCapReceiver - Receiver Window", nullptr, nullptr);
	if (!window) {
		std::cerr << "[GLFW] create window failed\n";
		glfwTerminate();
		StopUDPThread();
		return -1;
	}

	glfwMakeContextCurrent(window);
	glfwSwapInterval(1);

	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glClearColor(0.1f, 0.12f, 0.14f, 1.0f);

	// ImGui setup
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO(); (void)io;
	ImGui::StyleColorsDark();
	ImGui_ImplGlfw_InitForOpenGL(window, true);
	ImGui_ImplOpenGL3_Init("#version 130");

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

		DrawSkeletonHierarchical();

		// ImGui UI
		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();

		ImGui::Begin("Status / Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
		ImGui::Text("Listening port: %u", g_listenPort.load());
		bool dm = g_directMode.load();
		if (ImGui::Checkbox("Direct suit mode (raw broadcast port 5000)", &dm)) {
			StopUDPThread();
			if (dm) StartUDPThread(5000, true);
			else StartUDPThread(14043, false);
		}
		if (ImGui::Button("Calibrate")) CalibrateSkeleton();
		ImGui::Text("Has received data: %s", g_hasReceivedData.load() ? "YES" : "NO");
		ImGui::End();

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

	std::cout << "[Main] Exiting cleanly\n";
	return 0;
}
