#include "BookFusionPromptActivity.h"

#if CROSSINK_BOOKFUSION

#include <utility>

#include "MappedInputManager.h"
#include "activities/ActivityResult.h"

BookFusionPromptActivity::BookFusionPromptActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                   std::string text)
    : Activity("BookFusionPrompt", renderer, mappedInput), text_(std::move(text)) {}

void BookFusionPromptActivity::onEnter() {
  Activity::onEnter();
  // Shown over a reader page whose touchscreen may be disabled (as ConfirmationActivity does).
  mappedInput.setReaderTouchscreenOverride(true);
  const char* options[] = {tr(STR_STAY_HERE), tr(STR_CONTINUE)};
  popup_.show(text_.c_str(), options, 2, 0, [this](const int index) {
    ActivityResult result{OptionSelectionResult{static_cast<uint8_t>(index == kContinue ? kContinue : kStayHere)}};
    result.isCancelled = false;
    setResult(std::move(result));
    finish();
  });
  popup_.setPrimaryOptionIndex(kContinue);
  requestUpdate(true);
}

void BookFusionPromptActivity::onExit() {
  mappedInput.setReaderTouchscreenOverride(false);
  Activity::onExit();
}

void BookFusionPromptActivity::render(RenderLock&&) { popup_.processRender(renderer, mappedInput); }

void BookFusionPromptActivity::loop() {
  if (popup_.handleInput(mappedInput, [this] { requestUpdate(); })) return;
  // Dismissed without a choice (Back or a tap outside): nothing decided.
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

#endif  // CROSSINK_BOOKFUSION
