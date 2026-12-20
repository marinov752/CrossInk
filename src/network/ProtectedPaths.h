#pragma once

#include <string.h>
#include <strings.h>

#include <string>

#include "../bookfusion/BookFusionConfig.h"

// Credential stores no web request (file manager, plugin endpoints) or plugin
// manifest may read or write: their passwords are obfuscated with a device
// key, so the files must stay on the device. Mirrors the getFilePath() of
// WifiCredentialStore, OpdsServerStore and KOReaderCredentialStore. Prefix
// match, so the stores' temp/backup siblings are covered too.
// CrossInk fork (X4 Pro builds only; other targets keep the one store file,
// bookfusion.json): "/.crosspoint/bookfusion" is a prefix on purpose. It covers the
// sign-in store (bookfusion.json), the per-book states (bookfusion/), the
// highlight maps (bookfusion-hl/) and the recovery file with note text
// (bookfusion-recovery/): a network client that could rewrite a map could make
// the next sync delete highlights on BookFusion.
namespace protectedpaths {

#if CROSSINK_BOOKFUSION
inline constexpr const char* BOOKFUSION_FILES = "/.crosspoint/bookfusion";
#else
inline constexpr const char* BOOKFUSION_FILES = "/.crosspoint/bookfusion.json";
#endif

inline constexpr const char* SENSITIVE_FILES[] = {"/.crosspoint/xfer",
                                                  "/.crosspoint/usb-upload.tmp",
                                                  "/.crosspoint/wifi.json",
                                                  "/.crosspoint/opds.json",
                                                  "/.crosspoint/koreader.json",
                                                  "/.crosspoint/wifi.bin",
                                                  "/.crosspoint/plugin-install.txt",
                                                  "/.crosspoint/settings.json",
                                                  "/.crosspoint/settings.bin",
                                                  "/.crosspoint/crossink-settings.json",
                                                  BOOKFUSION_FILES};

#if CROSSINK_BOOKFUSION
// The one file under the BookFusion prefix that stays reachable: the sync log
// holds no token and no book or note text (ids, counts, status codes), and it
// is how a sync problem is diagnosed over File Transfer.
inline constexpr const char* BOOKFUSION_SYNC_LOG = "/.crosspoint/bookfusion/sync.log";
#endif

// SdFat also opens a name by its generated 8.3 alias (".crosspoint" is
// CROSSP~1), which no spelling check can map back to the long name.
inline bool isShortAlias(const char* first, const char* last) {
  const char* tilde = static_cast<const char*>(memchr(first, '~', static_cast<size_t>(last - first)));
  if (!tilde || tilde + 1 >= last) return false;
  const char* dot = static_cast<const char*>(memchr(first, '.', static_cast<size_t>(last - first)));
  const size_t base = static_cast<size_t>((dot ? dot : last) - first);
  const size_t ext = dot ? static_cast<size_t>(last - dot - 1) : 0;
  if (base > 8 || ext > 3) return false;
  if (tilde[1] >= '0' && tilde[1] <= '9') return true;
  // SdFat switches colliding long names to ~HHHH, where the first hex digit
  // need not be numeric (FatFile::makeUniqueSfn). Keep ordinary a~b names valid.
  const char* suffixEnd = dot ? dot : last;
  if (suffixEnd - tilde != 5) return false;
  for (const char* c = tilde + 1; c < suffixEnd; ++c) {
    if (!((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'F') || (*c >= 'a' && *c <= 'f'))) return false;
  }
  return true;
}

inline bool isSensitivePath(const char* path, const bool includeParents = false, const bool transferFilesOnly = false) {
  if (!path) return true;
  for (const unsigned char* c = reinterpret_cast<const unsigned char*>(path); *c; ++c) {
    if (*c < 32 || *c == 127 || *c == '\\') return true;
  }
  // Canonicalise first ("//", "/./" and ".." would otherwise dodge the prefix
  // match while still opening the same file).
  std::string canon;
  canon.reserve(strlen(path) + 1);
  int depth = 0;
  for (const char* seg = path; *seg;) {
    while (*seg == '/') seg++;
    const char* end = strchr(seg, '/');
    const size_t len = end ? static_cast<size_t>(end - seg) : strlen(seg);
    if (len == 2 && seg[0] == '.' && seg[1] == '.') {
      const size_t slash = canon.rfind('/');
      canon.erase(slash == std::string::npos ? 0 : slash);
      if (depth > 0) depth--;
    } else {
      // SdFat skips leading spaces and drops trailing dots and spaces when it
      // opens a name, so compare the name it would actually open.
      const char* first = seg;
      const char* last = seg + len;
      while (first < last && *first == ' ') first++;
      while (last > first && (last[-1] == '.' || last[-1] == ' ')) last--;
      if (len > 1 && first == last) return true;
      // The stores sit two levels deep; an alias further down cannot reach one.
      if (depth < 2 && isShortAlias(first, last)) return true;
      if (first < last) {
        canon += '/';
        canon.append(first, static_cast<size_t>(last - first));
        depth++;
      }
    }
    seg += len;
  }
#if CROSSINK_BOOKFUSION
  if (strcasecmp(canon.c_str(), BOOKFUSION_SYNC_LOG) == 0) return false;
#endif
  for (const char* file : SENSITIVE_FILES) {
    if (transferFilesOnly && file != SENSITIVE_FILES[0] && file != SENSITIVE_FILES[1]) continue;
    // FAT names are case-insensitive.
    if (strncasecmp(canon.c_str(), file, strlen(file)) == 0) return true;
    if (includeParents && canon.size() < strlen(file) && file[canon.size()] == '/' &&
        strncasecmp(canon.c_str(), file, canon.size()) == 0)
      return true;
  }
  return false;
}

#if CROSSINK_BOOKFUSION
// CrossInk fork: a plugin keeps its sign-in token as plain JSON in "token.json"
// in its own folder (the BookFusion plugin declares token {file: "token.json"}).
// The firmware reads and writes that file itself, so it cannot be a sensitive
// path; the web file manager, WebDAV and GET /plugin use this check instead and
// never hand the file to a network client. The name is matched wherever the
// file sits, so moving or renaming its folder does not expose it. True also for
// a path this cannot judge.
inline bool isPluginTokenFile(const char* path) {
  if (!path) return true;
  // The last real segment, named the way SdFat would open it (see isSensitivePath).
  const char* nameFirst = nullptr;
  const char* nameLast = nullptr;
  for (const char* seg = path; *seg;) {
    while (*seg == '/') seg++;
    const char* end = strchr(seg, '/');
    const size_t len = end ? static_cast<size_t>(end - seg) : strlen(seg);
    if (len == 2 && seg[0] == '.' && seg[1] == '.') return true;  // no caller needs a parent reference
    const char* first = seg;
    const char* last = seg + len;
    while (first < last && *first == ' ') first++;
    while (last > first && (last[-1] == '.' || last[-1] == ' ')) last--;
    if (first < last) {
      nameFirst = first;
      nameLast = last;
    }
    seg += len;
  }
  if (!nameFirst) return false;
  const size_t length = static_cast<size_t>(nameLast - nameFirst);
  static constexpr char NAME[] = "token.json";
  if (length == sizeof(NAME) - 1 && strncasecmp(nameFirst, NAME, length) == 0) return true;
  // Its 8.3 alias (TOKEN~1.JSO).
  return length > 6 && strncasecmp(nameFirst, "token~", 6) == 0 && isShortAlias(nameFirst, nameLast);
}
#endif

// A plugin-supplied path (web request or device.json): absolute, no parent
// refs, not a credential store.
inline bool isPluginPath(const std::string& p) {
  return p.size() > 1 && p[0] == '/' && p.size() <= 240 && p.find("..") == std::string::npos &&
         p.find('\0') == std::string::npos && !isSensitivePath(p.c_str(), true);
}

}  // namespace protectedpaths
