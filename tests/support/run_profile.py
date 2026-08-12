#!/usr/bin/env python3
"""Run test suites with strict summaries, deadlines, and process cleanup."""

import os
import re
import signal
import subprocess
import sys
import time

SUMMARY = re.compile(
    r"^Summary: (\d+) passed, (\d+) failed, (\d+) skipped, (\d+) total$"
)
DEPENDENCY_SUITES = {
    "bin/tests/test_db",
    "bin/tests/test_auth",
    "bin/tests/test_history",
    "bin/tests/test_race_cond",
    "bin/tests/test_tetrisdb",
}


def terminate(group, wait=True):
    try:
        os.killpg(group, signal.SIGTERM)
    except (ProcessLookupError, PermissionError):
        return
    if not wait:
        return
    deadline = time.monotonic() + 1.0
    while time.monotonic() < deadline:
        try:
            os.killpg(group, 0)
        except (ProcessLookupError, PermissionError):
            return
        time.sleep(0.02)
    try:
        os.killpg(group, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass


def run_suite(spec, mode, timeout):
    command = spec.split("::")
    suite = command[0]
    env = os.environ.copy()
    if mode == "ci" and suite in DEPENDENCY_SUITES:
        env["TETRISH_NO_RUNNER"] = "1"
    if mode in {"full", "live"} and suite in DEPENDENCY_SUITES:
        env["TETRISH_REQUIRE_RUNNER"] = "1"

    started = time.monotonic()
    try:
        process = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=env,
            start_new_session=True,
        )
    except OSError as exc:
        print(f"FAIL  {suite} (0.00s): cannot start: {exc}")
        return (0, 1, 0, 1), False
    timed_out = False
    try:
        output, _ = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        terminate(process.pid)
        output, _ = process.communicate()
    finally:
        terminate(process.pid, wait=False)

    sys.stdout.write(output)
    summaries = [SUMMARY.fullmatch(line) for line in output.splitlines()]
    summaries = [match for match in summaries if match]
    error = None
    counts = (0, 1, 0, 1)
    if timed_out:
        error = f"monotonic deadline exceeded after {timeout:g}s"
    elif len(summaries) != 1:
        error = f"expected exactly one valid summary, found {len(summaries)}"
    else:
        counts = tuple(map(int, summaries[0].groups()))
        passed, failed, skipped, total = counts
        if passed + failed + skipped != total:
            error = "summary counts do not add up"
        elif process.returncode != 0:
            error = f"child exited with status {process.returncode}"
        elif failed:
            error = f"child reported {failed} failed cases"
        elif skipped and not (mode in {"fast", "ci"} and suite in DEPENDENCY_SUITES):
            error = f"{skipped} undeclared or forbidden skipped cases"

    elapsed = time.monotonic() - started
    if error:
        if counts[1] == 0:
            counts = (counts[0], 1, counts[2], counts[3] + 1)
        print(f"FAIL  {suite} ({elapsed:.2f}s): {error}")
    else:
        print(f"PASS  {suite} ({elapsed:.2f}s)")
    return counts, error is None


def main():
    if len(sys.argv) < 3 or sys.argv[1] not in {"fast", "full", "live", "ci"}:
        print("usage: run_all.sh fast|full|live|ci suite[::arg] ...", file=sys.stderr)
        return 2
    mode = sys.argv[1]
    timeout = float(os.environ.get("TEST_TIMEOUT_S", "120"))
    totals = [0, 0, 0, 0]
    passed_suites = 0
    for spec in sys.argv[2:]:
        counts, ok = run_suite(spec, mode, timeout)
        totals = [left + right for left, right in zip(totals, counts)]
        passed_suites += int(ok)

    total_suites = len(sys.argv) - 2
    print("\nTest profile summary")
    print("Summary: %d passed, %d failed, %d skipped, %d total" % tuple(totals))
    print(
        f"Suites: {passed_suites} passed, {total_suites - passed_suites} failed, "
        f"{total_suites} total"
    )
    return 0 if passed_suites == total_suites else 1


if __name__ == "__main__":
    raise SystemExit(main())
