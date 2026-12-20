add_executable(SectionPersistenceTest
  SectionPersistenceTest.cpp
  EpubProgressPersistenceTest.cpp
  SectionHtmlCacheTest.cpp
  SectionPersistenceLinkStubs.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Section.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
)

target_include_directories(SectionPersistenceTest PRIVATE
  ${REPO_ROOT}/freeink-sdk/libs/book/ContentProtection/include
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib/InflateReader
  ${REPO_ROOT}/lib/uzlib/src
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Epub/Epub/parsers
  ${REPO_ROOT}/lib/Epub/Epub/css
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/ZipFile
  ${REPO_ROOT}/lib/MemoryBudget
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/XmlParserUtils
)

target_link_libraries(SectionPersistenceTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  expat
)

gtest_discover_tests(SectionPersistenceTest)

# CrossInk fork: the X4 Pro branch of Section (CROSSINK_BOOKFUSION): the images-left-out mark.
add_executable(BookFusionSectionImagesTest
  BookFusionSectionImagesTest.cpp
  SectionPersistenceLinkStubs.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Section.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
)
get_target_property(SECTION_PERSISTENCE_INCLUDES SectionPersistenceTest INCLUDE_DIRECTORIES)
target_include_directories(BookFusionSectionImagesTest PRIVATE ${SECTION_PERSISTENCE_INCLUDES})
target_compile_definitions(BookFusionSectionImagesTest PRIVATE CROSSINK_BOOKFUSION=1)
target_link_libraries(BookFusionSectionImagesTest PRIVATE crosspoint_test_common GTest::gtest_main expat)
gtest_discover_tests(BookFusionSectionImagesTest)

# CrossInk fork: Section.cpp as the X4 Pro builds it (CROSSINK_BOOKFUSION=1): the fork-only cache magic.
add_executable(BookFusionSectionCacheTest
  BookFusionSectionCacheTest.cpp
  SectionPersistenceLinkStubs.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Section.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
)
get_target_property(BOOKFUSION_SECTION_INCLUDES SectionPersistenceTest INCLUDE_DIRECTORIES)
target_include_directories(BookFusionSectionCacheTest PRIVATE ${BOOKFUSION_SECTION_INCLUDES})
target_compile_definitions(BookFusionSectionCacheTest PRIVATE CROSSINK_BOOKFUSION=1)
target_link_libraries(BookFusionSectionCacheTest PRIVATE crosspoint_test_common GTest::gtest_main expat)
gtest_discover_tests(BookFusionSectionCacheTest)
