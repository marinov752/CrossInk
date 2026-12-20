#pragma once

// Test books for the BookFusion position tests.
//
// The crosspoint-sync fixture (fixtureBook) is ported from crosspoint-sync test/bookfusion-position.test.ts,
// MIT License, Copyright (c) 2026 Justin Mitchell.

#include <Epub.h>

#include <map>
#include <string>
#include <vector>

namespace bfpos_test {

// Default body of the crosspoint-sync fixture's second chapter.
inline constexpr const char* kDefaultBody = "<h1>Title</h1><p>Pre\xF0\x9F\x98\x80<em>bold</em> tail&amp;end</p>";

// The crosspoint-sync fixture: EPUB/package.opf with <guide/> before <spine> (package step /8), two
// itemrefs, chapter 2 = <html xmlns=...><head/><extra/><body>BODY</body></html> (body step /6).
Epub fixtureBook(const std::string& body = kDefaultBody);

// A book with one OPF and the given chapters (OEBPS/chN.xhtml, itemrefs in order).
Epub simpleBook(const std::vector<std::string>& chapters);

// Wraps a body fragment into a chapter document.
std::string chapter(const std::string& body);

// Resolves a manifest href against the OPF directory: joined, "."/".." removed, percent-decoded.
std::string resolveHref(const std::string& baseDir, const std::string& href);

// Fills epub.spine from container.xml and the OPF with ContentOpfParser's rule: every <itemref> with an
// idref that names an earlier manifest <item>, in document order; others dropped.
bool computeCrossInkSpine(Epub& epub, std::string* error = nullptr);

// Loads all entries of a .epub file and computes its spine.
bool loadEpubFile(const std::string& path, Epub& epub, std::string* error = nullptr);

// Test EPUBs shipped with the repository (test/epubs/*.epub), absolute paths.
std::vector<std::string> repoTestEpubs();

}  // namespace bfpos_test
