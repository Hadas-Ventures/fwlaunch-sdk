#!/usr/bin/env python3
"""The fwlaunch command, outside west: python3 scripts/fwlaunch.py help"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from fwlaunch_tool.cli import run  # noqa: E402

if __name__ == "__main__":
    sys.exit(run(sys.argv[1:]))
