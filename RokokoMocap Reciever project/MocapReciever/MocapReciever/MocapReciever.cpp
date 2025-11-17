// Filename: MocapReceiver.cpp
// Build: Visual Studio 2022, Windows 11
// Libraries: Winsock2, OpenGL/GLFW, GLM

// ------------------------ system includes ------------------------
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <string>
#include <thread>
#include <mutex>
#include <vector>

// ------------------------ GLM experimental enable ------------------------
#define GLM_ENABLE_EXPERIMENTAL   // MOET HIER STAAN — vóór elke GLM include!

// ------------------------ GLM includes ------------------------
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

// ------------------------ OpenGL includes ------------------------
#include <GLFW/glfw3.h>


#pragma comment(lib, "ws2_32.lib")

// ------------------------ UDP Receiver ------------------------
std::mutex dataMutex;
struct Bone {
	std::string name;
	glm::quat rotation;
};
std::vector<Bone> skeleton;

// UDP Thread
void ReceiveData(int port) {
	WSADATA wsaData;
	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
		std::cerr << "WSAStartup failed" << std::endl;
		return;
	}

	SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (sock == INVALID_SOCKET) {
		std::cerr << "Socket creation failed" << std::endl;
		return;
	}

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = INADDR_ANY;

	if (bind(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
		std::cerr << "Bind failed" << std::endl;
		return;
	}

	char buffer[2048];
	sockaddr_in sender{};
	int senderSize = sizeof(sender);

	while (true) {
		int bytes = recvfrom(sock, buffer, sizeof(buffer) - 1, 0, (sockaddr*)&sender, &senderSize);
		if (bytes > 0) {
			buffer[bytes] = '\0';
			std::string msg(buffer);

			std::lock_guard<std::mutex> lock(dataMutex);
			skeleton.clear();
			size_t start = 0;
			size_t end = msg.find('|');
			while (end != std::string::npos) {
				std::string boneData = msg.substr(start, end - start);
				size_t sep = boneData.find(';');
				if (sep != std::string::npos) {
					std::string name = boneData.substr(0, sep);
					std::string qstr = boneData.substr(sep + 1);
					float qx, qy, qz, qw;
					if (sscanf_s(qstr.c_str(), "%f,%f,%f,%f", &qx, &qy, &qz, &qw) == 4) {
						skeleton.push_back({ name, glm::quat(qw, qx, qy, qz) });
					}
				}
				start = end + 1;
				end = msg.find('|', start);
			}
		}
	}
}

// ------------------------ OpenGL Display ------------------------
void DrawSkeleton() {
	std::lock_guard<std::mutex> lock(dataMutex);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glBegin(GL_LINES);
	glColor3f(0.0f, 1.0f, 0.0f);

	float baseX = 0.0f;
	for (auto& b : skeleton) {
		// Dummy visualization: lijn van origin naar rotated y-axis
		glm::vec3 end = glm::rotate(b.rotation, glm::vec3(0, 0.2f, 0));  // werkt nu
		glVertex3f(baseX, 0.0f, 0.0f);
		glVertex3f(baseX + end.x, end.y, end.z);
		baseX += 0.3f;
	}
	glEnd();
}

// ------------------------ Main ------------------------
int main() {
	int udpPort = 14043; // poort Rokoko Studio stream
	std::thread udpThread(ReceiveData, udpPort);

	if (!glfwInit()) return -1;
	GLFWwindow* window = glfwCreateWindow(800, 600, "Mocap Preview", NULL, NULL);
	if (!window) { glfwTerminate(); return -1; }
	glfwMakeContextCurrent(window);
	glEnable(GL_DEPTH_TEST);

	while (!glfwWindowShouldClose(window)) {
		DrawSkeleton();
		glfwSwapBuffers(window);
		glfwPollEvents();
	}

	glfwTerminate();
	udpThread.join();
	return 0;
}
