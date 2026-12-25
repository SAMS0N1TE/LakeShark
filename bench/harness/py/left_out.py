"""Stands in for a test that cannot be built or started here: says what is missing and counts as skipped."""
import sys

print("SKIP: " + " ".join(sys.argv[1:]))
sys.exit(77)
