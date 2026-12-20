#include <BookFusionPageSearch.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using bookfusion::pagesearch::findPage;
using bookfusion::pagesearch::kUnknownSource;
using bookfusion::pagesearch::Result;

namespace {

constexpr uint32_t U = kUnknownSource;

Result find(const std::vector<uint32_t>& firsts, const int center, const uint32_t sourceOffset,
            const bool complete = true) {
  return findPage(static_cast<int>(firsts.size()), complete, center, sourceOffset,
                  [&firsts](const int page) { return firsts.at(static_cast<size_t>(page)); });
}

// Page i starts at source offset 100 * i.
std::vector<uint32_t> textPages(const int count) {
  std::vector<uint32_t> firsts;
  for (int i = 0; i < count; ++i) firsts.push_back(static_cast<uint32_t>(100 * i));
  return firsts;
}

}  // namespace

TEST(BookFusionPageSearch, FindsThePageInsideTheWindow) {
  const auto pages = textPages(20);
  EXPECT_EQ(find(pages, 5, 0).page, 0);
  EXPECT_EQ(find(pages, 5, 512).page, 5);
  EXPECT_EQ(find(pages, 5, 599).page, 5);
  EXPECT_EQ(find(pages, 5, 600).page, 6);
}

TEST(BookFusionPageSearch, SearchesBeforeAndAfterTheWindow) {
  const auto pages = textPages(60);
  EXPECT_EQ(find(pages, 30, 250).page, 2);    // before the window
  EXPECT_EQ(find(pages, 10, 5050).page, 50);  // after it
  EXPECT_EQ(find(pages, 10, 99999).page, 59);
  EXPECT_FALSE(find(pages, 10, 99999).retry);
}

TEST(BookFusionPageSearch, PagesWithoutTextTakeTheNextKnownValue) {
  const std::vector<uint32_t> pages = {0, U, U, 300, 400, U, 600};
  EXPECT_EQ(find(pages, 0, 350).page, 3);
  EXPECT_EQ(find(pages, 0, 650).page, 6);
}

// Review S3: an image-only chapter (no page has a known word source range)
// used to land on the window end (center + 8). It now keeps the layout
// estimate.
TEST(BookFusionPageSearch, ImageOnlyChapterKeepsTheLayoutEstimate) {
  const std::vector<uint32_t> imageOnly(30, U);
  EXPECT_EQ(find(imageOnly, 0, 0).page, 0);
  EXPECT_EQ(find(imageOnly, 12, 0).page, 12);
  const std::vector<uint32_t> shortPlates(5, U);
  EXPECT_EQ(find(shortPlates, 0, 0).page, 0);
}

TEST(BookFusionPageSearch, TextBeforeAnImageOnlyWindowKeepsTheEstimateToo) {
  // Text pages, then 20 image pages: the target lies in the images.
  std::vector<uint32_t> pages = textPages(5);
  pages.resize(25, U);
  EXPECT_EQ(find(pages, 15, 500).page, 15);
}

TEST(BookFusionPageSearch, IncompleteChapterAsksToRetryAtItsEnd) {
  const auto pages = textPages(10);
  const Result tail = find(pages, 5, 5000, false);
  EXPECT_TRUE(tail.retry);
  EXPECT_EQ(tail.page, -1);
  const Result inside = find(pages, 5, 450, false);
  EXPECT_FALSE(inside.retry);
  EXPECT_EQ(inside.page, 4);
  const Result empty = find({}, 0, 0, false);
  EXPECT_TRUE(empty.retry);
  EXPECT_EQ(find({}, 0, 0, true).page, -1);
  EXPECT_FALSE(find({}, 0, 0, true).retry);
}

TEST(BookFusionPageSearch, CenterIsClamped) {
  const auto pages = textPages(4);
  EXPECT_EQ(find(pages, 99, 150).page, 1);
  EXPECT_EQ(find(pages, -5, 350).page, 3);
}
