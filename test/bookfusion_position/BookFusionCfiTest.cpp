#include <BookFusionCfi.h>
#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>

using namespace bookfusion;

namespace {

std::unique_ptr<ParsedCfi> parse(const std::string& text, CfiError expected = CfiError::None) {
  auto parsed = std::make_unique<ParsedCfi>();
  EXPECT_EQ(parseCfi(text.c_str(), *parsed), expected)
      << text << " -> " << cfiErrorName(parseCfi(text.c_str(), *parsed));
  return parsed;
}

std::string assertion(const ParsedCfi& cfi, const CfiStep& step) {
  return std::string(cfi.text + step.assertPos, step.assertLen);
}

std::string stepsOf(const CfiPointRef& point) {
  std::string out;
  for (uint8_t i = 0; i < point.stepCount(); ++i) out += "/" + std::to_string(point.step(i).index);
  if (point.hasOffset) out += ":" + std::to_string(point.offset);
  return out;
}

TEST(BookFusionCfi, ParsesRealBookFusionPointCfi) {
  const auto cfi = parse("epubcfi(/6/36!/4/2/16/1:339)");
  EXPECT_EQ(cfi->packageStep.index, 6u);
  EXPECT_EQ(cfi->itemStep.index, 36u);
  EXPECT_FALSE(cfi->isRange);
  EXPECT_EQ(stepsOf(cfiStartPoint(*cfi)), "/4/2/16/1:339");
}

TEST(BookFusionCfi, ParsesRealBookFusionRangeCfiWithBodyAssertion) {
  const auto cfi = parse("epubcfi(/6/30!/4[Silo2_Body-7]/2/24,/1:0,/1:1)");
  EXPECT_TRUE(cfi->isRange);
  EXPECT_EQ(cfi->itemStep.index, 30u);
  EXPECT_EQ(cfi->parentCount, 3);
  EXPECT_EQ(assertion(*cfi, cfi->steps[0]), "Silo2_Body-7");
  EXPECT_EQ(stepsOf(cfiStartPoint(*cfi)), "/4/2/24/1:0");
  EXPECT_EQ(stepsOf(cfiEndPoint(*cfi)), "/4/2/24/1:1");
  EXPECT_TRUE(cfiAssertionMatches(*cfi, cfi->steps[0], "Silo2_Body-7"));
  EXPECT_FALSE(cfiAssertionMatches(*cfi, cfi->steps[0], "Silo2_Body-8"));
}

TEST(BookFusionCfi, PercentEncodedCyrillicIdAssertionMatchesTheRawId) {
  // encodeURIComponent("глава-1"), as BookFusion's web reader writes it.
  const auto cfi = parse("epubcfi(/6/8!/4[%D0%B3%D0%BB%D0%B0%D0%B2%D0%B0-1]/2/1:3)");
  const char* id = "\xD0\xB3\xD0\xBB\xD0\xB0\xD0\xB2\xD0\xB0-1";
  EXPECT_TRUE(cfiAssertionMatches(*cfi, cfi->steps[0], id));
  // The literal (not decoded) form also matches an id that really is "%D0...".
  EXPECT_TRUE(cfiAssertionMatches(*cfi, cfi->steps[0], "%D0%B3%D0%BB%D0%B0%D0%B2%D0%B0-1"));
  EXPECT_FALSE(cfiAssertionMatches(*cfi, cfi->steps[0], "glava-1"));
  uint32_t plain = 0;
  uint32_t decoded = 0;
  cfiAssertionHashes(*cfi, cfi->steps[0], plain, decoded);
  EXPECT_EQ(decoded, fnv1a32(id, strlen(id)));
  EXPECT_NE(plain, decoded);
}

TEST(BookFusionCfi, EscapedAssertionsUnescapeAndIgnoreParameters) {
  const auto cfi = parse("epubcfi(/8/4!/6/2[a^]!/^;b]/1:2[he,llo;s=b])");
  EXPECT_FALSE(cfi->isRange);  // the ',' inside the text assertion is not a range separator
  EXPECT_TRUE(cfiAssertionMatches(*cfi, cfi->steps[1], "a]!/;b"));
  EXPECT_EQ(stepsOf(cfiStartPoint(*cfi)), "/6/2/1:2");
  const auto withParams = parse("epubcfi(/6/4!/4[chap01;vnd.foo=bar]/2/1:0)");
  EXPECT_TRUE(cfiAssertionMatches(*withParams, withParams->steps[0], "chap01"));
  // A percent sign that is not followed by two hex digits stays literal.
  const auto stray = parse("epubcfi(/6/4!/4[50%off]/2/1:0)");
  EXPECT_TRUE(cfiAssertionMatches(*stray, stray->steps[0], "50%off"));
}

TEST(BookFusionCfi, AcceptsHtmlLevelOddStepAndOffsetAfterEvenStep) {
  const auto end = parse("epubcfi(/6/14!/5:0)");
  EXPECT_EQ(stepsOf(cfiStartPoint(*end)), "/5:0");
  const auto even = parse("epubcfi(/6/4!/4/2:7)");
  EXPECT_EQ(stepsOf(cfiStartPoint(*even)), "/4/2:7");
  const auto chapterStart = parse("epubcfi(/6/4!)");
  EXPECT_EQ(cfiStartPoint(*chapterStart).stepCount(), 0);
  const auto bodyOnly = parse("epubcfi(/8/2!/4)");
  EXPECT_EQ(stepsOf(cfiStartPoint(*bodyOnly)), "/4");
}

TEST(BookFusionCfi, AcceptsAssertionsOnEveryStepUpTo512Characters) {
  const std::string head = "epubcfi(/6[spine]/4[item]!/4[";
  const std::string tail = "]/1:0)";
  const std::string longCfi = head + std::string(kMaxCfiLen - head.size() - tail.size(), 'x') + tail;
  ASSERT_EQ(longCfi.size(), kMaxCfiLen);
  const auto cfi = parse(longCfi);
  EXPECT_EQ(cfi->steps[0].assertLen, kMaxCfiLen - head.size() - tail.size());
  parse(head + std::string(kMaxCfiLen + 1 - head.size() - tail.size(), 'x') + tail, CfiError::TooLong);

  std::string deep = "epubcfi(/6/4!";
  for (int i = 0; i < kMaxCfiSteps; ++i) deep += "/2";
  parse(deep + ")");
  parse(deep + "/2)", CfiError::TooManySteps);
}

TEST(BookFusionCfi, RangeStartAndEndPoints) {
  const auto cfi = parse("epubcfi(/8/4!/6,/4/2/1:0,/4/3:5)");
  EXPECT_EQ(stepsOf(cfiStartPoint(*cfi)), "/6/4/2/1:0");
  EXPECT_EQ(stepsOf(cfiEndPoint(*cfi)), "/6/4/3:5");
  const auto offsetsOnly = parse("epubcfi(/6/4!/4/2/1,:3,:5)");
  EXPECT_EQ(stepsOf(cfiStartPoint(*offsetsOnly)), "/4/2/1:3");
  EXPECT_EQ(stepsOf(cfiEndPoint(*offsetsOnly)), "/4/2/1:5");
}

// Review F4: a range end local may be as deep as a point. It was capped at 32 steps while encodeRange emits
// end locals of up to 47 (ChapterWalker::kMaxDepth - 1), which decodeRange then rejected as BadCfi.
TEST(BookFusionCfi, RangeEndLocalsMayBeAsDeepAsPoints) {
  static_assert(kMaxCfiRangeEndSteps == kMaxCfiSteps);
  std::string end;
  for (int i = 0; i + 1 < kMaxCfiRangeEndSteps; ++i) end += "/2";
  const auto cfi = parse("epubcfi(/6/2!/4,/2/1:0," + end + "/1:1)");
  EXPECT_EQ(cfi->endLocalCount, kMaxCfiRangeEndSteps);
  EXPECT_EQ(cfiEndPoint(*cfi).stepCount(), 1 + kMaxCfiRangeEndSteps);
  EXPECT_EQ(cfiEndPoint(*cfi).step(kMaxCfiRangeEndSteps).index, 1u);
  parse("epubcfi(/6/2!/4,/2/1:0,/2" + end + "/1:1)", CfiError::TooManySteps);
}

struct Rejection {
  const char* cfi;
  CfiError error;
};

class BookFusionCfiRejects : public ::testing::TestWithParam<Rejection> {};

TEST_P(BookFusionCfiRejects, WithDistinctErrors) { parse(GetParam().cfi, GetParam().error); }

// The syntax half of crosspoint-sync's "rejects invalid or unsupported CFI without guessing" table, plus more.
INSTANTIATE_TEST_SUITE_P(
    Table, BookFusionCfiRejects,
    ::testing::Values(Rejection{"not a cfi", CfiError::NotCfi}, Rejection{"epubcfi(/6/4!/4", CfiError::NotCfi},
                      Rejection{"", CfiError::NotCfi}, Rejection{"epubcfi()", CfiError::BadPackagePath},
                      Rejection{"epubcfi(/8/4!/6/4/1:0/2)", CfiError::StepAfterOffset},
                      Rejection{"epubcfi(/8/4!/6/4,/1:0)", CfiError::BadRange},
                      Rejection{"epubcfi(/8/4!/6/4,,/1:2)", CfiError::EmptyRangePart},
                      Rejection{"epubcfi(/8/4!/6/4,/1:0,/1:1,/1:2)", CfiError::BadRange},
                      Rejection{"epubcfi(/8,/4!/6/4/1:0,/1:2)", CfiError::BadRange},
                      Rejection{"epubcfi(/8/4!/6/4@1:2)", CfiError::SpatialOffset},
                      Rejection{"epubcfi(/8/4!/6/4/1:2@3:4)", CfiError::SpatialOffset},
                      Rejection{"epubcfi(/8/4!/6/4/1:2~3.5)", CfiError::TemporalOffset},
                      Rejection{"epubcfi(/8/4!/6/4[unterminated)", CfiError::UnterminatedAssertion},
                      Rejection{"epubcfi(/8/4!/6/4[a^)", CfiError::UnterminatedAssertion},
                      Rejection{"epubcfi(/8/4/6/4)", CfiError::BadPackagePath},
                      Rejection{"epubcfi(/8/4)", CfiError::MissingIndirection},
                      Rejection{"epubcfi(/8!/6/4)", CfiError::BadPackagePath},
                      Rejection{"epubcfi(/7/4!/6)", CfiError::BadPackagePath},
                      Rejection{"epubcfi(/8/4:3!/6)", CfiError::BadPackagePath},
                      Rejection{"epubcfi(/8/4!/6!/4)", CfiError::ExtraIndirection},
                      Rejection{"epubcfi(/8/4!/6,/4!/2,/4/3)", CfiError::ExtraIndirection},
                      Rejection{"epubcfi(/8/04!/6)", CfiError::BadStep},
                      Rejection{"epubcfi(/8/0!/6)", CfiError::BadStep}, Rejection{"epubcfi(/8/4!/)", CfiError::BadStep},
                      Rejection{"epubcfi(/8/4!/6/1:01)", CfiError::BadStep},
                      Rejection{"epubcfi(/8/4!/6/1:)", CfiError::BadStep},
                      Rejection{"epubcfi(/8/4!/6/1234567890)", CfiError::NumberOverflow},
                      Rejection{"epubcfi(/8/4!/6/1:1234567890)", CfiError::NumberOverflow},
                      Rejection{"epubcfi(/8/4!/6/3/2)", CfiError::OddStepNotLast},
                      Rejection{"epubcfi(/8/4!/6,/3/2/1:0,/4/1:0)", CfiError::OddStepNotLast},
                      Rejection{"epubcfi(/8/4!/6/2:3,/1:0,/1:2)", CfiError::OffsetBeforeRange},
                      Rejection{"epubcfi(/8/4!/6 /4)", CfiError::UnexpectedChar},
                      Rejection{"epubcfi(/8/4!/6/4x)", CfiError::UnexpectedChar}));

TEST(BookFusionCfi, NullInput) {
  auto cfi = std::make_unique<ParsedCfi>();
  EXPECT_EQ(parseCfi(nullptr, *cfi), CfiError::Null);
}

TEST(BookFusionCfi, FormatsPointAndRangeCfisLikeCrosspointSync) {
  char out[kMaxCfiLen + 1];
  const uint32_t pointSteps[] = {6, 4};
  CfiOutPoint point{pointSteps, 2, true, 3, 5};
  EXPECT_EQ(formatPointCfi(out, sizeof(out), 8, 4, point), strlen("epubcfi(/8/4!/6/4/3:5)"));
  EXPECT_STREQ(out, "epubcfi(/8/4!/6/4/3:5)");

  const uint32_t bodyOnly[] = {4};
  CfiOutPoint body{bodyOnly, 1, false, 0, 0};
  formatPointCfi(out, sizeof(out), 8, 2, body);
  EXPECT_STREQ(out, "epubcfi(/8/2!/4)");

  // epubRangeCfi(epub(), 1, 9, 18) == "epubcfi(/8/4!/6/4,/2/1:0,/3:5)"
  const uint32_t startSteps[] = {6, 4, 2};
  CfiOutPoint start{startSteps, 3, true, 1, 0};
  CfiOutPoint end{pointSteps, 2, true, 3, 5};
  formatRangeCfi(out, sizeof(out), 8, 4, start, end);
  EXPECT_STREQ(out, "epubcfi(/8/4!/6/4,/2/1:0,/3:5)");
  // Same text node: the slot is never shared.
  CfiOutPoint sameStart{pointSteps, 2, true, 1, 0};
  CfiOutPoint sameEnd{pointSteps, 2, true, 1, 5};
  formatRangeCfi(out, sizeof(out), 8, 4, sameStart, sameEnd);
  EXPECT_STREQ(out, "epubcfi(/8/4!/6/4,/1:0,/1:5)");

  // Round trip through the parser.
  auto parsed = std::make_unique<ParsedCfi>();
  ASSERT_EQ(parseCfi("epubcfi(/8/4!/6/4,/2/1:0,/3:5)", *parsed), CfiError::None);
  EXPECT_EQ(stepsOf(cfiStartPoint(*parsed)), "/6/4/2/1:0");
  EXPECT_EQ(stepsOf(cfiEndPoint(*parsed)), "/6/4/3:5");

  // Too small a buffer: nothing but an empty string.
  char tiny[12];
  EXPECT_EQ(formatPointCfi(tiny, sizeof(tiny), 8, 4, point), 0u);
  EXPECT_STREQ(tiny, "");
  EXPECT_EQ(formatRangeCfi(out, sizeof(out), 8, 4, body, end), 0u);  // range ends need text slots
}

}  // namespace
