#!/usr/bin/env python3
"""Run all dashboard unit tests and print a clean ASCII summary table."""
from pathlib import Path
import sys
import time
import unittest


class TableResult(unittest.TestResult):
    def __init__(self):
        super().__init__()
        self.rows: list[tuple[str, str, str]] = []

    def _desc(self, test) -> str:
        doc = test.shortDescription()
        return doc if doc else test._testMethodName

    def addSuccess(self, test):
        super().addSuccess(test)
        self.rows.append((test._testMethodName, self._desc(test), "PASS"))

    def addSkip(self, test, reason):
        super().addSkip(test, reason)
        self.rows.append((test._testMethodName, self._desc(test), "SKIP"))

    def addFailure(self, test, err):
        super().addFailure(test, err)
        self.rows.append((test._testMethodName, self._desc(test), "FAIL"))

    def addError(self, test, err):
        super().addError(test, err)
        self.rows.append((test._testMethodName, self._desc(test), "ERROR"))


def main() -> int:
    dash_dir = Path(__file__).resolve().parent
    sys.path.insert(0, str(dash_dir))

    print("\n")
    print("=== Dashboard Unit Tests (app, analysis, live stream, overlay) ===")
    print("Verifies JSON parsing, bounded history, pause/seek controls, live paired")
    print("streaming, latency analyzer, and overlay /peek summaries.")
    print()

    suite = unittest.defaultTestLoader.discover(str(dash_dir), pattern="test_*.py")
    result = TableResult()
    t0 = time.monotonic()
    suite.run(result)
    elapsed = time.monotonic() - t0

    name_w = max((len(r[0]) for r in result.rows), default=10)
    desc_w = max((len(r[1]) for r in result.rows), default=20)
    sep = f"+-{'-' * name_w}-+-{'-' * desc_w}-+--------+"

    print(sep)
    print(f"| {'Test':<{name_w}} | {'What it verifies':<{desc_w}} | {'Status':<6} |")
    print(sep)
    for name, desc, status in result.rows:
        short = desc if len(desc) <= desc_w else desc[: desc_w - 3] + "..."
        print(f"| {name:<{name_w}} | {short:<{desc_w}} | {status:<6} |")
    print(sep)

    passed = sum(1 for _, _, s in result.rows if s == "PASS")
    skipped = sum(1 for _, _, s in result.rows if s == "SKIP")
    failed = len(result.failures) + len(result.errors)
    print(
        f"Summary: {passed} passed, {skipped} skipped, {failed} failed "
        f"({len(result.rows)} total in {elapsed:.2f}s)"
    )

    if result.failures or result.errors:
        print()
        for test, tb in result.failures + result.errors:
            print(f"--- {test} ---")
            print(tb)
        print("\n")
        return 1
    print("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
