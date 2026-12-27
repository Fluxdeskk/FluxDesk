"""Stream a packaging phase to Actions and keep its output for failure diagnostics."""
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


def test_reports():
    return {p: p.stat().st_mtime_ns for p in Path(".").glob("build*/ci-*.xml")}


def report_tests(before, label, summary):
    for path, modified in test_reports().items():
        if before.get(path) == modified:
            continue
        try:
            cases = ET.parse(path).findall(".//testcase")
        except (OSError, ET.ParseError) as error:
            print(f"::warning::Unable to read {path}: {error}")
            continue
        skipped = sum(case.find("skipped") is not None for case in cases)
        print(f"  - {len(cases)} tests, {skipped} skipped in `{path.name}`", file=summary)
        for case in cases:
            output = case.findtext("system-out", "")
            if case.get("name") == "echo-canceller":
                match = re.search(r"CPU: .*? ([0-9]+\.[0-9]+)% of real time", output)
                if match:
                    cost = float(match[1])
                    message = f"Echo cancellation used {cost:.3f}% of real time (target 2%)"
                    print(f"  - {message}", file=summary)
                    if cost >= 2:
                        print(f"::warning::{label} / {message}")
            if case.find("failure") is not None:
                # Surface the assertion outside the collapsed phase log.
                reason = re.search(r"^FAILED: (.+)$", output, re.MULTILINE)
                name = case.get("name", "")
                if reason and re.fullmatch(r"[A-Za-z0-9_.-]+", name):
                    detail = reason[1][:400].replace("%", "%25").replace("\r", "%0D")
                    print(f"::error::{label} / {name} / {detail}")


def main(phase, *command):
    logs = Path("build-ci-logs")
    logs.mkdir(exist_ok=True)
    label = f"{os.environ['RUNNER_OS']} {os.environ['RUNNER_ARCH']} / {phase}"
    print(f"::group::{label} ({os.environ['GITHUB_SHA'][:12]})", flush=True)
    start = time.monotonic()
    before = test_reports()
    # Only copy CTest identifiers into Markdown, never arbitrary test output.
    failed, again = set(), set()  # The latter passed once they ran a second time.
    failure = re.compile(rb"Test\s+#\d+: ([A-Za-z0-9_.-]+)\s+\.*\*\*\*(Failed|Timeout|Exception|Not Run)")
    success = re.compile(rb"Test\s+#\d+: ([A-Za-z0-9_.-]+)\s+\.*\s+Passed")
    with (logs / f"{phase}.log").open("wb") as log:
        try:
            with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as child:
                for line in child.stdout:
                    match = failure.search(line)
                    if match:
                        failed.add(match[1].decode())
                    elif (match := success.search(line)) and match[1].decode() in failed:
                        failed.discard(match[1].decode())
                        again.add(match[1].decode())
                    log.write(line)
                    sys.stdout.buffer.write(line)
                    sys.stdout.buffer.flush()
                code = child.wait()
        except OSError as error:
            print(error, file=sys.stderr)
            log.write(str(error).encode())
            code = 1
    elapsed = round(time.monotonic() - start)
    print("\n::endgroup::")
    result = f"{label} exited with code {code} after {elapsed}s"
    if failed:
        result += ". CTest reported failures in " + ", ".join(sorted(failed))
    print(("::error::" if code else "") + result)
    twice = f"{label}: passed only when repeated: " + ", ".join(sorted(again))
    if again:
        print(f"::warning::{twice}")
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
        print(f"- {result}", file=summary)
        if again:
            print(f"- {twice}", file=summary)
        report_tests(before, label, summary)
    return code


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
