"""The destructive cells test must exclude every reader, including new ones."""
import json
from pathlib import Path
import subprocess
import sys

fixture = Path(sys.argv[2])
if not fixture.is_dir(): sys.exit(f'no map cells in {fixture}: test_cartocore_cells_fixture makes them (ctest does it first)')
tests = json.loads(subprocess.check_output(
    ["ctest", "--show-only=json-v1"], cwd=fixture.parent))["tests"]
locked = set()
for test in tests:
    props = {p["name"]: p["value"] for p in test["properties"]}
    if "carto_cells_inputs" in props.get("FIXTURES_REQUIRED", []):
        assert "carto_cells_fixture_dir" in props.get("RESOURCE_LOCK", []), test["name"]
        locked.add(test["name"])
assert {"test_cartocore_cells", "test_map_open_country", "test_map_pan"} <= locked, locked
print("Isolated fixture users", sorted(locked))
