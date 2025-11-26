#pragma once
class TextRenderer {
public:
    void SetWaitingMessage(bool show) { m_showWaiting = show; }
    void Draw();
private:
    bool m_showWaiting = false;
};
#pragma once
