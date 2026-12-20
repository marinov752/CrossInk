#!/usr/bin/env python3
"""Helpers for the device-TLS check (test/bookfusion_tls). No network.

  wolf_config.py flags <platformio.ini> <env>
      Prints, separated by ';', the -D names of that environment's build_flags that configure wolfSSL,
      so the host build of the library follows the device build.
  wolf_config.py pins <BookFusionTrust.cpp> <out.pem>
      Writes the pinned roots (the PEM blocks in the source) to a file.
"""
import configparser
import re
import sys

WOLF_NAME = re.compile(r"^(WOLFSSL_|HAVE_|WC_|NO_|FP_|TFM_|ECC_|SP_|RSA_|USE_FAST_MATH|FREEINK_WOLFSSL_)")


def build_flags(config, section, seen=()):
    if section in seen or not config.has_section(section):
        return ""
    if config.has_option(section, "build_flags"):
        text = config.get(section, "build_flags")
    elif config.has_option(section, "extends"):
        return build_flags(config, config.get(section, "extends").strip(), seen + (section,))
    else:
        return ""
    def expand(match):
        return build_flags(config, match.group(1), seen + (section,))
    return re.sub(r"\$\{([^.}]+)\.build_flags\}", expand, text)


def flags(ini, env):
    config = configparser.ConfigParser(interpolation=None, comment_prefixes=(";", "#"), inline_comment_prefixes=None)
    config.read(ini, encoding="utf-8")
    section = "env:" + env
    if not config.has_section(section):
        sys.exit("no [%s] in %s" % (section, ini))
    names = []
    for token in build_flags(config, section).split():
        if not token.startswith("-D"):
            continue
        name = token[2:]
        if WOLF_NAME.match(name) and name not in names:
            names.append(name)
    if "WOLFSSL_USER_SETTINGS" not in names:
        sys.exit("[%s] does not build wolfSSL with WOLFSSL_USER_SETTINGS" % section)
    sys.stdout.write(";".join(names))


def pins(source, out):
    text = open(source, encoding="utf-8").read()
    lines = re.findall(r'^\s*"([A-Za-z0-9+/= -]+)\\n"\s*;?\s*$', text, re.M)
    pem = "\n".join(lines) + "\n"
    if pem.count("-----BEGIN CERTIFICATE-----") < 1 or pem.count("-----BEGIN") != pem.count("-----END"):
        sys.exit("no PEM blocks found in " + source)
    open(out, "w", encoding="ascii").write(pem)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "flags":
        flags(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 4 and sys.argv[1] == "pins":
        pins(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
