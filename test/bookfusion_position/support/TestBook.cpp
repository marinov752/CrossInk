#include "TestBook.h"

#include <expat.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>

#include "ZipArchive.h"

#ifndef BFPOS_REPO_ROOT
#error "BFPOS_REPO_ROOT must be defined"
#endif

namespace bfpos_test {

namespace {

constexpr char kContainer[] =
    "<container><rootfiles><rootfile full-path=\"EPUB/package.opf\" "
    "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";

bool fail(std::string* error, const std::string& message) {
  if (error) *error = message;
  return false;
}

int hexValue(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string percentDecode(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hexValue(text[i + 1]) >= 0 && hexValue(text[i + 2]) >= 0) {
      out += static_cast<char>(hexValue(text[i + 1]) * 16 + hexValue(text[i + 2]));
      i += 2;
    } else {
      out += text[i];
    }
  }
  return out;
}

// --- container.xml ---------------------------------------------------------------------------------------

struct ContainerState {
  std::string fullPath;
};

void XMLCALL containerStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* state = static_cast<ContainerState*>(userData);
  if (strcmp(name, "rootfile") != 0 || !state->fullPath.empty()) return;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], "full-path") == 0) state->fullPath = atts[i + 1];
  }
}

// --- OPF (ContentOpfParser's spine rule) -------------------------------------------------------------------

struct OpfState {
  enum class Where { Start, Package, Manifest, Spine, Other } where = Where::Start;
  int depth = 0;
  int otherDepth = 0;
  std::map<std::string, std::string> manifest;  // id -> href
  std::vector<std::string> spineHrefs;
  std::string baseDir;
};

bool isOpf(const char* name, const char* local) {
  static const std::string ns = "http://www.idpf.org/2007/opf|";
  const std::string n = name;
  return n == local || n == ns + local;
}

const char* attr(const XML_Char** atts, const char* name) {
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], name) == 0) return atts[i + 1];
  }
  return nullptr;
}

void XMLCALL opfStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* s = static_cast<OpfState*>(userData);
  ++s->depth;
  using W = OpfState::Where;
  switch (s->where) {
    case W::Start:
      if (isOpf(name, "package")) s->where = W::Package;
      break;
    case W::Package:
      if (isOpf(name, "manifest")) {
        s->where = W::Manifest;
      } else if (isOpf(name, "spine")) {
        s->where = W::Spine;
      } else if (isOpf(name, "metadata") || isOpf(name, "guide")) {
        s->where = W::Other;
        s->otherDepth = s->depth;
      }
      break;
    case W::Manifest:
      if (isOpf(name, "item")) {
        const char* id = attr(atts, "id");
        const char* href = attr(atts, "href");
        s->manifest.emplace(id ? id : "", href ? href : "");
      }
      break;
    case W::Spine:
      if (isOpf(name, "itemref")) {
        const char* idref = attr(atts, "idref");
        if (!idref) break;
        const auto it = s->manifest.find(idref);
        if (it != s->manifest.end()) s->spineHrefs.push_back(resolveHref(s->baseDir, it->second));
      }
      break;
    case W::Other:
      break;
  }
}

void XMLCALL opfEnd(void* userData, const XML_Char* name) {
  auto* s = static_cast<OpfState*>(userData);
  using W = OpfState::Where;
  if (s->where == W::Manifest && isOpf(name, "manifest")) s->where = W::Package;
  if (s->where == W::Spine && isOpf(name, "spine")) s->where = W::Package;
  if (s->where == W::Other && s->depth == s->otherDepth) s->where = W::Package;
  --s->depth;
}

}  // namespace

std::string resolveHref(const std::string& baseDir, const std::string& href) {
  const std::string joined = baseDir + href;
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= joined.size()) {
    const size_t slash = joined.find('/', start);
    const std::string part = joined.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (part == "..") {
      if (!parts.empty()) parts.pop_back();
    } else if (!part.empty() && part != ".") {
      parts.push_back(part);
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  std::string out;
  for (const auto& part : parts) out += (out.empty() ? "" : "/") + part;
  return percentDecode(out);
}

bool computeCrossInkSpine(Epub& epub, std::string* error) {
  epub.spine.clear();
  const auto container = epub.files.find("META-INF/container.xml");
  if (container == epub.files.end()) return fail(error, "no container.xml");
  ContainerState containerState;
  {
    XML_Parser parser = XML_ParserCreate(nullptr);
    XML_SetUserData(parser, &containerState);
    XML_SetStartElementHandler(parser, containerStart);
    const bool ok =
        XML_Parse(parser, container->second.data(), static_cast<int>(container->second.size()), 1) != XML_STATUS_ERROR;
    XML_ParserFree(parser);
    if (!ok || containerState.fullPath.empty()) return fail(error, "bad container.xml");
  }
  const auto opf = epub.files.find(containerState.fullPath);
  if (opf == epub.files.end()) return fail(error, "no OPF " + containerState.fullPath);
  OpfState state;
  const size_t slash = containerState.fullPath.find_last_of('/');
  state.baseDir = slash == std::string::npos ? "" : containerState.fullPath.substr(0, slash + 1);
  XML_Parser parser = XML_ParserCreateNS(nullptr, '|');
  XML_SetUserData(parser, &state);
  XML_SetElementHandler(parser, opfStart, opfEnd);
  const bool ok = XML_Parse(parser, opf->second.data(), static_cast<int>(opf->second.size()), 1) != XML_STATUS_ERROR;
  XML_ParserFree(parser);
  if (!ok) return fail(error, "bad OPF");
  epub.spine = std::move(state.spineHrefs);
  return true;
}

Epub fixtureBook(const std::string& body) {
  Epub epub;
  epub.files["META-INF/container.xml"] = kContainer;
  epub.files["EPUB/package.opf"] =
      "<package><metadata/><manifest><item id=\"a\" href=\"../Text/ch%201.xhtml\"/><item id=\"b\" "
      "href=\"../Text/ch%202.xhtml\"/></manifest><guide/><spine><itemref idref=\"a\"/><itemref "
      "idref=\"b\"/></spine></package>";
  epub.files["Text/ch 1.xhtml"] = "<html><head/><body><p>First</p></body></html>";
  epub.files["Text/ch 2.xhtml"] =
      "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head/><extra/><body>" + body + "</body></html>";
  computeCrossInkSpine(epub);
  return epub;
}

std::string chapter(const std::string& body) {
  return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html "
         "xmlns=\"http://www.w3.org/1999/xhtml\">\n<head><title>T</title>"
         "</head>\n<body>" +
         body + "</body>\n</html>\n";
}

Epub simpleBook(const std::vector<std::string>& chapters) {
  Epub epub;
  epub.files["META-INF/container.xml"] =
      "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
      "</rootfiles></container>";
  std::string manifest;
  std::string spine;
  for (size_t i = 0; i < chapters.size(); ++i) {
    const std::string id = "c" + std::to_string(i);
    const std::string href = "ch" + std::to_string(i) + ".xhtml";
    manifest += "<item id=\"" + id + "\" href=\"" + href + "\" media-type=\"application/xhtml+xml\"/>";
    spine += "<itemref idref=\"" + id + "\"/>";
    epub.files["OEBPS/" + href] = chapters[i];
  }
  epub.files["OEBPS/content.opf"] =
      "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\"><metadata/>"
      "<manifest>" +
      manifest + "</manifest><spine>" + spine + "</spine></package>";
  computeCrossInkSpine(epub);
  return epub;
}

bool loadEpubFile(const std::string& path, Epub& epub, std::string* error) {
  ZipArchive zip;
  if (!zip.open(path, error)) return false;
  epub = Epub{};
  if (!zip.readAll(epub.files, error)) return false;
  return computeCrossInkSpine(epub, error);
}

std::vector<std::string> repoTestEpubs() {
  std::vector<std::string> paths;
  const std::filesystem::path dir = std::filesystem::path(BFPOS_REPO_ROOT) / "test" / "epubs";
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (entry.path().extension() == ".epub") paths.push_back(entry.path().string());
  }
  std::sort(paths.begin(), paths.end());
  return paths;
}

}  // namespace bfpos_test
