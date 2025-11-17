#pragma once
#include <string>

// Forward declare ImGui types
struct ImGuiIO;

class TextRenderer {
public:
	void SetWaitingMessage(bool show) { m_showWaiting = show; }

	// Call per frame in your draw loop
	void Draw();

private:
	bool m_showWaiting = false;
};
