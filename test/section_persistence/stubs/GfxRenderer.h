#pragma once

#include <cstdint>

class FontCacheManager;

class GfxRenderer {
 public:
  uint32_t publisherUsage = 0;
  uint32_t publisherSignature = 0;
  mutable uint32_t restoredPublisherUsage = 0;
  uint32_t bookFontUsage() const { return publisherUsage; }
  uint32_t bookFontLoaded() const { return publisherUsage; }
  uint32_t bookFontSignature(uint32_t) const { return publisherSignature; }
  bool restoreBookFonts(uint32_t mask, uint32_t loaded, uint32_t signature) const {
    restoredPublisherUsage = mask;
    return loaded == mask && signature == publisherSignature;
  }
  FontCacheManager* getFontCacheManager() const { return nullptr; }
  bool isSdCardFont(int) const { return false; }
  bool releaseSdCardFontForLowMemory(int, bool = false) { return false; }

  // Counts loans; nested loans stay inert, as on the device.
  uint32_t loans = 0;
  bool lent = false;
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer& renderer) : renderer_(renderer), active_(!renderer.lent) {
      if (active_) {
        renderer_.lent = true;
        ++renderer_.loans;
      }
    }
    ~FrameBufferLoan() {
      if (active_) renderer_.lent = false;
    }
    FrameBufferLoan(const FrameBufferLoan&) = delete;
    FrameBufferLoan& operator=(const FrameBufferLoan&) = delete;

   private:
    GfxRenderer& renderer_;
    bool active_;
  };
};
