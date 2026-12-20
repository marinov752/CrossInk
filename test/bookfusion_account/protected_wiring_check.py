#!/usr/bin/env python3
"""Guard: the three network doors still ask the BookFusion path checks.

BookFusionProtectedPathsTest covers what protectedpaths::isPluginTokenFile() and isSensitivePath() answer.
This checks that the servers still call them where it matters, because no test here runs the File Transfer
servers: a deleted call would serve a plugin's sign-in token again while every other test stays green.
It reads the source; it does not prove what a server answers.

  GET /plugin          src/network/CrossPointPluginServer.cpp  before the file is opened
  web file manager     src/network/CrossPointWebServer.cpp     isProtectedPath(), before the hidden-files exit
  WebDAV               src/network/WebDAVHandler.cpp           WebDAVHandler::isProtectedPath()

Usage: protected_wiring_check.py <repo root>
"""
import os
import re
import sys


def code(text):
    """The source without // comments, so a commented-out call does not count."""
    return re.sub(r"//[^\n]*", "", text)


def body(text, start, end):
    at = text.find(start)
    if at < 0:
        return None
    stop = text.find(end, at + len(start))
    return text[at:stop] if stop >= 0 else None


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    read = lambda rel: code(open(os.path.join(root, rel), encoding="utf-8").read())
    errors = []

    # GET /plugin: between building the path and opening the file, both checks answer 404.
    part = body(read("src/network/CrossPointPluginServer.cpp"), 'const std::string path = pluginDir + "/" + file.c_str();',
                "Storage.open(path.c_str(), O_RDONLY)")
    if part is None:
        errors.append("CrossPointPluginServer.cpp: the GET /plugin file handler was not found (update this check)")
    elif not re.search(r"if \(protectedpaths::isPluginTokenFile\(path\.c_str\(\)\) \|\| "
                       r"protectedpaths::isSensitivePath\(path\.c_str\(\)\)\) \{\s*"
                       r"server->send\(404, [^;]*\);\s*return;", part):
        errors.append("CrossPointPluginServer.cpp: GET /plugin opens the file without asking isPluginTokenFile() "
                      "and isSensitivePath() first")

    # Web file manager: the token check sits before the Show hidden files exit.
    part = body(read("src/network/CrossPointWebServer.cpp"), "bool isProtectedPath(const String& path) {",
                "if (SETTINGS.showHiddenFiles) return false;")
    if part is None:
        errors.append("CrossPointWebServer.cpp: isProtectedPath() was not found (update this check)")
    else:
        for name in ("isSensitivePath", "isPluginTokenFile"):
            if not re.search(r"if \(protectedpaths::%s\(path\.c_str\(\)\)\) return true;" % name, part):
                errors.append("CrossPointWebServer.cpp: isProtectedPath() does not refuse on %s() before the "
                              "Show hidden files exit" % name)

    # WebDAV: the same two checks open isProtectedPath().
    part = body(read("src/network/WebDAVHandler.cpp"), "bool WebDAVHandler::isProtectedPath(const String& path) const {",
                "while (start < (int)path.length())")
    if part is None:
        errors.append("WebDAVHandler.cpp: isProtectedPath() was not found (update this check)")
    else:
        for name in ("isSensitivePath", "isPluginTokenFile"):
            if not re.search(r"if \(protectedpaths::%s\(path\.c_str\(\)\)\) return true;" % name, part):
                errors.append("WebDAVHandler.cpp: isProtectedPath() does not refuse on %s()" % name)

    for error in errors:
        print("FAIL: " + error)
    if not errors:
        print("ok: GET /plugin, the web file manager and WebDAV ask the BookFusion path checks")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
