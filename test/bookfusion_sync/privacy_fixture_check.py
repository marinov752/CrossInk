#!/usr/bin/env python3
"""Guard: the BookFusion account/sync fixtures hold synthetic values only.

Fails when a Cyrillic word outside the synthetic vocabulary below, or a number
that looks like a real BookFusion book id, shows up in the account/sync tests
or in the lib/BookFusion* sources. Real titles, authors and ids from a live
account must never be committed; add new synthetic words to ALLOWED_WORDS.

Usage: privacy_fixture_check.py <repo root>
"""
import os
import re
import sys

SCAN = ("test/bookfusion_account", "test/bookfusion_sync", "lib/BookFusionSync", "lib/BookFusionAccount")
EXTENSIONS = (".cpp", ".h", ".py", ".json", ".txt", ".md")

# Synthetic vocabulary of the fixtures (compared in lower case).
ALLOWED_WORDS = {
    "проба", "пр", "тест", "серия", "иван", "примерен", "мария", "примерна", "пробна", "пробната", "книга",
    "която", "има", "много", "дълго", "заглавие", "етикет", "глава", "й", "и", "ж", "п",
}
# Synthetic book ids are 1000000x; real BookFusion ids are other 8-digit numbers.
ALLOWED_NUMBERS = {"16777619"}  # FNV-1a prime

CYRILLIC_WORD = re.compile(r"[\u0400-\u04FF]+")
ID_LIKE = re.compile(r"(?<![\w.])\d{8}(?![\w.])")


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    problems = []
    for rel in SCAN:
        for folder, _, names in os.walk(os.path.join(root, rel)):
            for name in sorted(names):
                if not name.endswith(EXTENSIONS) or name == os.path.basename(__file__):
                    continue
                path = os.path.join(folder, name)
                with open(path, encoding="utf-8", errors="replace") as handle:
                    for number, line in enumerate(handle, 1):
                        where = "%s:%d" % (os.path.relpath(path, root), number)
                        for word in CYRILLIC_WORD.findall(line):
                            if word.lower() not in ALLOWED_WORDS:
                                problems.append("%s: Cyrillic word outside the synthetic vocabulary" % where)
                                break
                        for digits in ID_LIKE.findall(line):
                            if not digits.startswith("1000000") and digits not in ALLOWED_NUMBERS:
                                problems.append("%s: number that looks like a real BookFusion id" % where)
                                break
    for problem in problems:
        print(problem)
    print("privacy fixture check: %d problem(s)" % len(problems))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
