// MoCapReceiver.cpp
// Windows 11 x64, Visual Studio 2022
// Dependencies: Winsock2, GLFW, GLM, OpenGL, ImGui
//
// Dit bestand ondersteunt twee modi:
// - Studio mode (tekst/JSON via port 14043)
// - Direct suit mode (raw IMU broadcast, standaard port 5000)
//
// Om te wisselen: gebruik de ImGui toggle in het venster; thread wordt automatisch herstart.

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

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <glm/gtx/norm.hpp>
#include <glm/gtx/component_wise.hpp>

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#pragma comment(lib, "ws2_32.lib") // Winsock

// ----------------------------- Types & Globals -----------------------------
struct Bone {
	std::string name;
	glm::quat rotation;
};

static std::vector<Bone> g_skeleton;
static std::mutex g_skeletonMutex;

static std::atomic<bool> g_running{ false }; // controls the udp thread loop
static std::atomic<bool> g_hasReceivedData{ false };
static std::atomic<bool> g_directMode{ false }; // false = Studio (14043), true = Direct Suit (5000)
static std::atomic<unsigned short> g_listenPort{ 14043 };

static SOCKET g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

// Plausibele mapping voor 19 IMU sensoren (pas aan als jouw suit anders indexeert)
static const char* g_defaultBoneNames19[] = {
	"pelvis", "spine_lower", "spine_mid", "spine_upper", "neck",
	"head",
	"left_shoulder", "left_upper_arm", "left_lower_arm", "left_hand",
	"right_shoulder", "right_upper_arm", "right_lower_arm", "right_hand",
	"left_upper_leg", "left_lower_leg", "left_foot",
	"right_upper_leg", "right_lower_leg" // soms extra foot etc.
};

// ----------------------------- Helpers -----------------------------
static void CommitSkeleton(const std::vector<glm::quat>& quats, bool quatsAreLocal = true) {
	std::vector<Bone> out;
	size_t count = quats.size();
	for (size_t i = 0; i < count; ++i) {
		std::string name = (i < (sizeof(g_defaultBoneNames19) / sizeof(g_defaultBoneNames19[0]))) ? g_defaultBoneNames19[i] : ("bone_" + std::to_string(i));
		out.push_back({ name, quats[i] });
	}
	{
		std::lock_guard<std::mutex> lock(g_skeletonMutex);
		g_skeleton.clear();
		g_skeleton = std::move(out);
		g_hasReceivedData.store(true);
	}
}

// Probeer text-based formaat (zoals eerder: "Bone;qx,qy,qz,qw|...")
static bool TryParseTextBones(const std::string& msg) {
	// quick heuristic: if contains ';' and ',' then parse like before
	if (msg.find(';') == std::string::npos) return false;
	std::vector<glm::quat> parsed;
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
		parsed.push_back(glm::quat(qw, qx, qy, qz));
	}
	if (!parsed.empty()) {
		CommitSkeleton(parsed);
		return true;
	}
	return false;
}

// Probeer JSON-ish minimal parse (very simple, looks for "rotation":[qx,qy,qz,qw] patterns) - best-effort
static bool TryParseJsonLite(const std::string& msg) {
	// Very naive: scan for occurrences of '[' followed by 4 numbers and treat them as a quaternion sequence
	// This won't be robust for full Rokoko JSON but can catch simple arrays
	std::vector<glm::quat> parsed;
	size_t pos = 0;
	while (true) {
		size_t p = msg.find('[', pos);
		if (p == std::string::npos) break;
		size_t q = msg.find(']', p + 1);
		if (q == std::string::npos) break;
		std::string inner = msg.substr(p + 1, q - p - 1);
		// count numbers
		std::istringstream iss(inner);
		std::vector<float> nums;
		float v;
		while (iss >> v) {
			nums.push_back(v);
			if (iss.peek() == ',') iss.get();
		}
		// if we find groups of 4 floats, interpret as quat (qx,qy,qz,qw)
		if (nums.size() >= 4) {
			// take first 4 as a quaternion
			for (size_t i = 0; i + 3 < nums.size(); i += 4) {
				float qx = nums[i];
				float qy = nums[i + 1];
				float qz = nums[i + 2];
				float qw = nums[i + 3];
				parsed.push_back(glm::quat(qw, qx, qy, qz));
			}
		}
		pos = q + 1;
	}
	if (!parsed.empty()) {
		CommitSkeleton(parsed);
		return true;
	}
	return false;
}

// Probeer raw binary suit packet parsing (common format: 19 quats * 4 floats = 304 bytes)
// returns true on success
static bool TryParseRawSuitPacket(const char* data, int bytes) {
	// Common expected sizes: 19*4*4 = 304 bytes. We'll also accept 20*16 = 320, etc.
	const int quatBytes = 16; // 4 floats * 4 bytes
	if (bytes < quatBytes) return false;
	// See how many quaternions we can extract
	int possibleQuats = bytes / quatBytes;
	if (possibleQuats < 3) return false;
	std::vector<glm::quat> quats;
	quats.reserve(possibleQuats);
	// Assume little-endian float IEEE754
	for (int i = 0; i < possibleQuats; ++i) {
		int offset = i * quatBytes;
		float qx = 0, qy = 0, qz = 0, qw = 1;
		std::memcpy(&qx, data + offset + 0, sizeof(float));
		std::memcpy(&qy, data + offset + 4, sizeof(float));
		std::memcpy(&qz, data + offset + 8, sizeof(float));
		std::memcpy(&qw, data + offset + 12, sizeof(float));
		// Basic sanity: ignore NaNs or huge values
		if (!std::isfinite(qx) || !std::isfinite(qy) || !std::isfinite(qz) || !std::isfinite(qw)) break;
		// Normalize quaternion to be safe
		glm::quat q = glm::quat(qw, qx, qy, qz);
		if (glm::length2(q) < 1e-6f) q = glm::quat(1, 0, 0, 0);
		else q = glm::normalize(q);
		quats.push_back(q);
	}
	if (quats.empty()) return false;
	// Commit only if reasonable count (e.g. >= 10 or equal to 19)
	if ((int)quats.size() >= 10 || (int)quats.size() == 19) {
		CommitSkeleton(quats);
		return true;
	}
	return false;
}

// ----------------------------- UDP Receive Thread (multi-mode) -----------------------------
static void UDPLoopMultiMode(unsigned short port)
{
	// Start WSA per-thread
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

	// Allow address reuse (helpful)
	char opt = 1;
	setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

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
		tv.tv_usec = 200 * 1000; // 200ms

		int sel = select(0, &readfds, nullptr, nullptr, &tv);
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

			// First try text-based parse (Studio custom/text or my previous format)
			std::string msg(buffer.data(), bytes);
			bool parsed = false;

			if (!g_directMode.load()) {
				// Studio mode - try text or simple JSON-like
				parsed = TryParseTextBones(msg);
				if (!parsed) parsed = TryParseJsonLite(msg);
				if (!parsed) {
					// debug print for unknown payload (optional)
					// std::cout << "[UDP] Unrecognized studio payload, first 80 chars: " << msg.substr(0, std::min<size_t>(msg.size(),80)) << "\n";
				}
				else {
					// parsed as studio
					// debug: std::cout << "[UDP] Parsed studio packet, bytes="<<bytes<<"\n";
				}
			}
			else {
				// Direct suit mode - prefer raw binary; but also accept text if suit in debug mode sends ascii
				parsed = TryParseRawSuitPacket(buffer.data(), bytes);
				if (!parsed) {
					// fallback to text/json parse if raw parse fails
					parsed = TryParseTextBones(msg);
					if (!parsed) parsed = TryParseJsonLite(msg);
				}
				if (parsed) {
					// debug: std::cout << "[UDP] Parsed direct-suit packet, bytes="<<bytes<<"\n";
				}
				else {
					// unknown packet
					// std::cout << "[UDP] Unknown direct packet size="<<bytes<<"\n";
				}
			}
		}
	}

	// cleanup
	closesocket(sock);
	g_recvSocket = INVALID_SOCKET;
	WSACleanup();
	std::cout << "[UDP] UDP thread finished\n";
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

// ----------------------------- Thread control helpers -----------------------------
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
	// close socket to break recv
	if (g_recvSocket != INVALID_SOCKET) {
		closesocket(g_recvSocket);
		g_recvSocket = INVALID_SOCKET;
	}
	if (g_udpThread.joinable()) g_udpThread.join();
}

// ----------------------------- Main -----------------------------
int main()
{
	// Start default in Studio mode on port 14043
	StartUDPThread(14043, false);

	if (!glfwInit()) {
		std::cerr << "[GLFW] init failed\n";
		StopUDPThread();
		return -1;
	}

	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
	GLFWwindow* window = glfwCreateWindow(1000, 700, "MoCapReceiver - Reciever Window", nullptr, nullptr);
	if (!window) {
		std::cerr << "[GLFW] create window failed\n";
		glfwTerminate();
		StopUDPThread();
		return -1;
	}

	glfwMakeContextCurrent(window);
	glfwSwapInterval(1); // vsync on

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

	// Main loop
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

		// ImGui UI: status & mode controls
		ImGui_ImplOpenGL3_NewFrame();
		ImGui_ImplGlfw_NewFrame();
		ImGui::NewFrame();

		ImGui::Begin("Status / Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
		ImGui::Text("Listening port: %u", g_listenPort.load());
		ImGui::Checkbox("Direct suit mode (raw broadcast port 5000)", (bool*)&g_directMode);

		// If user toggles g_directMode via the checkbox, restart UDP thread with correct port
		static bool previousDirect = g_directMode.load();
		if (previousDirect != g_directMode.load()) {
			// restart thread
			StopUDPThread();
			if (g_directMode.load()) StartUDPThread(5000, true);
			else StartUDPThread(14043, false);
			previousDirect = g_directMode.load();
		}

		// Manual controls
		if (ImGui::Button("Restart UDP Listener")) {
			StopUDPThread();
			if (g_directMode.load()) StartUDPThread(5000, true);
			else StartUDPThread(14043, false);
		}
		if (ImGui::Button("Clear Skeleton")) {
			std::lock_guard<std::mutex> lock(g_skeletonMutex);
			g_skeleton.clear();
			g_hasReceivedData.store(false);
		}
		ImGui::Text("Has received data: %s", g_hasReceivedData.load() ? "YES" : "NO");
		ImGui::Text("Mode: %s", g_directMode.load() ? "Direct Suit" : "Studio");
		ImGui::Separator();
		ImGui::TextWrapped("Notes: For Direct Suit mode, make sure suit is in WiFi broadcast mode and your firewall allows UDP on port 5000.");
		ImGui::End();

		// Render ImGui
		ImGui::Render();
		ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

		glfwSwapBuffers(window);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	// Cleanup
	StopUDPThread();

	ImGui_ImplOpenGL3_Shutdown();
	ImGui_ImplGlfw_Shutdown();
	ImGui::DestroyContext();

	glfwDestroyWindow(window);
	glfwTerminate();

	std::cout << "[Main] Exiting cleanly\n";
	return 0;
}
