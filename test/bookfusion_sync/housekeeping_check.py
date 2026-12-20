#!/usr/bin/env python3
"""Release and merge housekeeping checks of the CrossInk BookFusion fork.

Static checks of things no native test can execute here: the release workflow,
the update address compiled into BookFusion builds and the release numbering.

Usage: housekeeping_check.py <repo root>
"""
import os
import re
import runpy
import subprocess
import sys
import unittest

ROOT = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", ".."))

FORK_URL = "https://api.github.com/repos/marinov752/CrossInk/releases/latest"
UPSTREAM_URL = "https://api.github.com/repos/uxjulia/CrossInk/releases/latest"
WORKFLOW = ".github/workflows/bookfusion-release.yml"


def read(relative):
    with open(os.path.join(ROOT, relative), encoding="utf-8") as handle:
        return handle.read()


def compiles(source, *flags):
    """Syntax-checks a C++ snippet against the repository's src/ tree."""
    command = [os.environ.get("CXX", "c++"), "-std=c++20", "-I", os.path.join(ROOT, "src"), *flags,
               "-x", "c++", "-fsyntax-only", "-"]
    result = subprocess.run(command, input=source, text=True, capture_output=True)
    return result.returncode == 0, result.stderr


class OtaUrlTest(unittest.TestCase):
    """A-M9 / B-M10: a BookFusion build follows the fork's releases however it was built."""

    SNIPPET = """
#include <string_view>
#include "bookfusion/BookFusionOtaUrl.h"
#ifndef CROSSINK_OTA_RELEASE_URL
#define CROSSINK_OTA_RELEASE_URL "%s"
#endif
static_assert(std::string_view(CROSSINK_OTA_RELEASE_URL) == "%s");
"""

    def check(self, expected, *flags):
        ok, stderr = compiles(self.SNIPPET % (UPSTREAM_URL, expected), *flags)
        self.assertTrue(ok, stderr)

    def test_x4_pro_build_defaults_to_the_fork(self):
        self.check(FORK_URL, "-DFREEINK_DEVICE_X4PRO=1")

    def test_x4_pro_simulator_defaults_to_the_fork(self):
        self.check(FORK_URL, "-DSIMULATOR_DEVICE_X4_PRO=1")

    def test_other_targets_keep_the_upstream_address(self):
        self.check(UPSTREAM_URL)
        self.check(UPSTREAM_URL, "-DFREEINK_DEVICE_X4PRO=0")

    def test_a_build_flag_still_wins(self):
        other = "https://api.github.com/repos/example/CrossInk/releases/latest"
        self.check(other, "-DFREEINK_DEVICE_X4PRO=1", '-DCROSSINK_OTA_RELEASE_URL="%s"' % other)

    def test_ota_updater_takes_the_default_before_its_own(self):
        source = read("src/network/OtaUpdater.cpp")
        include = source.find('#include "bookfusion/BookFusionOtaUrl.h"')
        fallback = source.find("#ifndef CROSSINK_OTA_RELEASE_URL")
        self.assertGreater(include, 0, "OtaUpdater.cpp does not include BookFusionOtaUrl.h")
        self.assertLess(include, fallback, "the fork default must come before the upstream default")


class ReleaseWorkflowTest(unittest.TestCase):
    """B-L3 / B-L4 / A-M9: least privilege, pinned actions, one branch, versions only go up."""

    def setUp(self):
        self.text = read(WORKFLOW)
        self.lines = self.text.splitlines()

    def test_no_permissions_outside_the_job(self):
        top_level = [line for line in self.lines if line.startswith("permissions:")]
        self.assertEqual(top_level, ["permissions: {}"])
        job_level = re.findall(r"^    permissions:\n((?:      .*\n)+)", self.text, re.M)
        self.assertEqual(len(job_level), 1, "exactly one job-level permissions block")
        granted = [line.split("#")[0].strip() for line in job_level[0].splitlines()]
        self.assertEqual(granted, ["contents: write"])

    def test_checkout_leaves_no_credentials(self):
        checkouts = [index for index, line in enumerate(self.lines) if "uses: actions/checkout@" in line]
        self.assertEqual(len(checkouts), 1)
        block = "\n".join(self.lines[checkouts[0]:checkouts[0] + 6])
        self.assertIn("persist-credentials: false", block)

    def test_actions_are_pinned_by_commit(self):
        uses = re.findall(r"^\s*(?:- )?uses:\s*(\S+)", self.text, re.M)
        self.assertTrue(uses)
        for action in uses:
            # A local composite action would bring its own tag-pinned actions with it.
            self.assertRegex(action, r"^[\w.-]+/[\w./-]+@[0-9a-f]{40}$", f"not pinned by commit: {action}")

    def test_token_reaches_only_the_release_steps(self):
        self.assertEqual(self.text.count("GH_TOKEN: ${{ github.token }}"), 2)
        self.assertNotIn("secrets.", self.text)

    def test_only_the_release_branch_can_release(self):
        self.assertRegex(self.text, r"(?m)^  RELEASE_BRANCH: bookfusion$")
        guard = self.text.find('if [ "$REF" != "refs/heads/${RELEASE_BRANCH}" ]')
        checkout = self.text.find("uses: actions/checkout@")
        self.assertGreater(guard, 0, "no branch guard")
        self.assertLess(guard, checkout, "the branch guard must run before anything else")
        self.assertIn("exit 1", self.text[guard:checkout])

    def test_version_comes_from_the_checked_script(self):
        self.assertIn("scripts/bookfusion_release_version.py", self.text)
        self.assertIn('--latest "$latest"', self.text)

    def test_update_address_is_not_injected_by_the_workflow(self):
        self.assertNotIn("PLATFORMIO_BUILD_FLAGS", self.text)
        self.assertIn("releases/latest", self.text)  # the built image is still checked for it


class ReleaseVersionTest(unittest.TestCase):
    """B-L4: the release version cannot go backwards."""

    @classmethod
    def setUpClass(cls):
        cls.module = runpy.run_path(os.path.join(ROOT, "scripts/bookfusion_release_version.py"))

    def next_version(self, base, tags, latest):
        return self.module["next_version"](base, tags, latest)

    def test_first_release(self):
        self.assertEqual(self.next_version("2.0.0", ["v2.0.0", "v2.0.0-rc3", "v1.6.1"], ""), "2.0.0.1")

    def test_next_build(self):
        tags = ["v2.0.0", "v2.0.0.1", "v2.0.0.2", "v2.0.0.10", "v1.6.1"]
        self.assertEqual(self.next_version("2.0.0", tags, "v2.0.0.10"), "2.0.0.11")

    def test_new_crossink_version_starts_at_build_one(self):
        self.assertEqual(self.next_version("2.0.1", ["v2.0.0.7"], "v2.0.0.7"), "2.0.1.1")

    def test_deleted_tags_cannot_move_latest_backwards(self):
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0.0", ["v2.0.0"], "v2.0.0.3")  # would be 2.0.0.1
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0.0", ["v2.0.0.1", "v2.0.0.2"], "v2.0.0.3")  # would repeat 2.0.0.3

    def test_older_base_cannot_release_below_latest(self):
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0.0", ["v2.0.0.4", "v2.1.0.2"], "v2.1.0.2")

    def test_three_part_latest_counts_as_build_zero(self):
        self.assertEqual(self.next_version("2.0.0", ["v2.0.0"], "v2.0.0"), "2.0.0.1")
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0.0", [], "v2.1.0")

    def test_unreadable_latest_or_base_is_refused(self):
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0.0", [], "nightly")
        with self.assertRaises(self.module["VersionError"]):
            self.next_version("2.0", [], "")

    def test_command_line(self):
        script = os.path.join(ROOT, "scripts/bookfusion_release_version.py")
        ok = subprocess.run([sys.executable, script, "--base", "2.0.0", "--latest", "v2.0.0.1"],
                            input="v2.0.0\nv2.0.0.1\n", text=True, capture_output=True)
        self.assertEqual((ok.returncode, ok.stdout.strip()), (0, "2.0.0.2"))
        bad = subprocess.run([sys.executable, script, "--base", "2.0.0", "--latest", "v2.0.0.5"],
                             input="v2.0.0\n", text=True, capture_output=True)
        self.assertEqual((bad.returncode, bad.stdout), (1, ""))
        self.assertIn("::error::", bad.stderr)


class SupportVersionTest(unittest.TestCase):
    """B-L15: the support export names a fork release (four parts) instead of "unknown"."""

    def support_version(self, release):
        captured = {}

        class Env(dict):
            """The parts of the SCons environment scripts/git_branch.py uses."""

            def __init__(self):
                super().__init__(PROJECT_DIR=ROOT, PIOENV="x4-pro")
                self.middleware = []

            def Append(self, **kwargs):
                captured.update(dict(d for d in kwargs.get("CPPDEFINES", []) if isinstance(d, tuple)))

            def Clone(self):
                return self

            def Object(self, node):
                return node

            def AddBuildMiddleware(self, callback, pattern):
                self.middleware.append(callback)

        env = Env()
        saved = dict(os.environ)
        os.environ.pop("CROSSINK_RC_HASH", None)
        os.environ["CROSSINK_RELEASE_VERSION"] = release
        try:
            with open(os.devnull, "w") as quiet:
                stdout, sys.stdout = sys.stdout, quiet
                try:
                    module = runpy.run_path(os.path.join(ROOT, "scripts/git_branch.py"))
                    module["inject_version"](env)
                    for callback in env.middleware:
                        callback(env, "BuildInfo.cpp")
                finally:
                    sys.stdout = stdout
        finally:
            os.environ.clear()
            os.environ.update(saved)
        return captured.get("CROSSINK_SUPPORT_VERSION", "").replace("\\", "").strip('"')

    def test_fork_release_version_is_reported(self):
        self.assertEqual(self.support_version("2.0.0.1"), "2.0.0.1")
        self.assertEqual(self.support_version("v2.0.1.12"), "2.0.1.12")

    def test_upstream_style_and_private_versions_as_before(self):
        self.assertEqual(self.support_version("2.0.0"), "2.0.0")
        self.assertEqual(self.support_version("2.0.0.1.5"), "unknown")
        self.assertEqual(self.support_version("PRIVATE_VERSION"), "unknown")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=1)
