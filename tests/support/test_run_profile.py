#!/usr/bin/env python3
"""Regression checks for the aggregate profile runner."""

import os
import subprocess
import sys
import tempfile

RUNNER = os.path.join(os.path.dirname(__file__), "run_profile.py")


def check(body, expected, mode="full", timeout="1"):
    with tempfile.NamedTemporaryFile("w", delete=False) as fixture:
        fixture.write("#!/bin/sh\n" + body)
        path = fixture.name
    os.chmod(path, 0o755)
    env = os.environ.copy()
    env["TEST_TIMEOUT_S"] = timeout
    result = subprocess.run(
        [sys.executable, RUNNER, mode, path],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=env,
    )
    os.unlink(path)
    assert (result.returncode == 0) == expected, result.stdout


check("printf 'Summary: 1 passed, 0 failed, 0 skipped, 1 total\\n'\n", True)
check("printf 'Summary: malformed\\n'\n", False)
check("printf 'Summary: 1 passed, 0 failed, 0 skipped, 2 total\\n'\n", False)
check("printf 'Summary: 1 passed, 0 failed, 0 skipped, 1 total\\n'; exit 3\n", False)
check("printf 'Summary: 0 passed, 0 failed, 1 skipped, 1 total\\n'\n", False)
check("sleep 5\n", False, timeout="0.05")
result = subprocess.run(
    [sys.executable, RUNNER, "full", "/definitely/missing/test-binary"],
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
    text=True,
)
assert result.returncode != 0 and "cannot start" in result.stdout, result.stdout
print("profile runner self-test: PASS")
