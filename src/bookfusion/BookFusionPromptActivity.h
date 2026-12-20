#pragma once

// The kept-position dialog for a newer BookFusion position (DESIGN.md §4 Pull
// 5-6): ConfirmationActivity's look ("Stay here" / "Continue"), but it tells an
// explicit choice from a dismissal (Back, a tap outside, the Home key):
//  - an option tapped: isCancelled == false, OptionSelectionResult{index}
//    (kStayHere or kContinue);
//  - dismissed: isCancelled == true and no data. Nothing is decided then, so
//    the sync records nothing and the next open asks again.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <I18n.h>

#include <string>

#include "activities/Activity.h"
#include "components/OptionPopup.h"

class BookFusionPromptActivity final : public Activity {
 public:
  static constexpr uint8_t kStayHere = 0;
  static constexpr uint8_t kContinue = 1;

  BookFusionPromptActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string text);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&& lock) override;
  bool allowPowerAsConfirmInReaderMode() const override { return true; }

 private:
  std::string text_;
  OptionPopup popup_;
};

#endif  // CROSSINK_BOOKFUSION
