"""Collect every tests/**/test_*.py with pytest, so no module can be orphaned
by a hand-maintained list."""
import pathlib
import sys

TESTS = str(pathlib.Path(__file__).resolve().parent)
if TESTS not in sys.path:
    sys.path.insert(0, TESTS)
