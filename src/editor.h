#pragma once
#include <cstdint>

namespace light
{
class Editor
{
  public:
    virtual ~Editor() = default;
    static constexpr int width = 412, height = 292;
    bool open(uintptr_t parent);
    void close();
    uintptr_t handle() const;
    void idle();
    void set(int index, float value);

  protected:
    virtual void gesture(int index, bool begin) = 0;
    virtual void write(int index, float value) = 0;
    virtual void poll() {}

  private:
    friend struct EditorMacAccess;
    struct WindowData;
    WindowData* window = nullptr;
    float values[11] = {1, -20, 4, 10, 2, 1, 100, 0, 0, 0, 0};
    bool dirty = true;
    int drag = -1, focus = -1;
    void change(int index, float value);
    void paint();
};
} // namespace light
