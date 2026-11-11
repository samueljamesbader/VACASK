#!/usr/bin/env python3
"""Run a netlist test that may ask to be skipped and compare its output with a snapshot.

usage: run_snapshot.py <simulator> <netlist> <snapshot> [<keep>]

The simulator is run as `vacask -dp <netlist>` with its output passed through.
A run that fails and prints a line starting with "SKIP:" exits with
SKIP_EXIT_CODE (see run_skippable.py), any other failed run fails the test.

The output is compared with the snapshot file starting at the line that begins
with "Simulating:". Lines reporting the elapsed time and lines starting with
"|===" are left out because they contain timings that differ from run to run.
If the regular expression <keep> is given, only the "Simulating:" line and the
lines it matches (re.search) are compared.

If the snapshot does not exist, or the environment variable UPDATE_TESTS is set
to 1, the snapshot is written and the test succeeds. Otherwise the test fails if the output differs from the snapshot.
"""
import difflib
import os
import re
import subprocess
import sys

SKIP_EXIT_CODE = 77

simulator, netlist, snapshot = sys.argv[1:4]
keep = re.compile(sys.argv[4]) if len(sys.argv) > 4 else None

proc = subprocess.run([simulator, '-dp', netlist], capture_output=True, text=True)
sys.stdout.write(proc.stdout)
sys.stderr.write(proc.stderr)
lines = proc.stdout.splitlines(keepends=True)
if proc.returncode != 0:
    if any(line.startswith('SKIP:') for line in lines):
        sys.exit(SKIP_EXIT_CODE)
    sys.exit(proc.returncode)

start = next((i for i, line in enumerate(lines) if line.startswith('Simulating:')), None)
if start is None:
    print("SNAPSHOT: no line starting with 'Simulating:' in the output.")
    sys.exit(1)
output = [line for line in lines[start:] if not line.lstrip().startswith(('Elapsed time:', '|==='))]
if keep:
    output = output[:1]+[line for line in output[1:] if keep.search(line)]

if os.environ.get('UPDATE_TESTS') == '1' or not os.path.exists(snapshot):
    with open(snapshot, 'w') as f:
        f.writelines(output)
    print(f"SNAPSHOT: written to {snapshot}.")
    sys.exit(0)

with open(snapshot) as f:
    expected = f.readlines()
if output != expected:
    print(f"SNAPSHOT: output differs from {snapshot}:")
    sys.stdout.writelines(difflib.unified_diff(expected, output, 'snapshot', 'output'))
    sys.exit(1)
