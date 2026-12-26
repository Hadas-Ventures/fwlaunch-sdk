"""The fwlaunch command: packs, signs and uploads releases, and sets devices up.

Run it as `west fwlaunch ...` in a west workspace, or as `python3 scripts/fwlaunch.py ...`.
"""

from .cli import Problem, main

__all__ = ["Problem", "main"]
