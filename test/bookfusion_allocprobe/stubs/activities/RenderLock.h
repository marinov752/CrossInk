#pragma once
class RenderLock {
 public:
  enum class Mode { Block, Try };
  RenderLock() = default;
  template <class T>
  explicit RenderLock(T&, Mode = Mode::Block) {}
  bool ownsLock() const { return true; }
  static bool heldByCurrentTask() { return true; }
};
