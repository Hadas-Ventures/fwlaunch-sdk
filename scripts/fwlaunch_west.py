"""west fwlaunch: the fwlaunch command, with what the workspace already knows.

It reads the workspace's .env, takes the product ID from the product's repository, and
finds the firmware in the build folder, build/ unless -d names another, as west flash does.
"""

import argparse
import os
import sys
from pathlib import Path

from west.commands import WestCommand

sys.path.insert(0, str(Path(__file__).resolve().parent))

from fwlaunch_tool import cli  # noqa: E402


class Fwlaunch(WestCommand):
    def __init__(self):
        super().__init__(
            "fwlaunch",
            "pack, sign and upload releases, and set devices up",
            cli.HELP,
            accepts_unknown_args=True,
        )

    def do_add_parser(self, parser_adder):
        parser = parser_adder.add_parser(
            self.name,
            help=self.help,
            description=self.description,
            formatter_class=argparse.RawDescriptionHelpFormatter,
            add_help=False,
        )
        return parser

    def do_run(self, args, unknown_args):
        env = Path(self.topdir) / ".env"
        if env.exists():
            cli.read_env_file(env)
        product = self._product()
        if product:
            os.environ.setdefault("FWLAUNCH_PRODUCT", product)
        if Path("build").is_dir():
            os.environ.setdefault("FWLAUNCH_BUILD_DIR", "build")
        try:
            cli.main(unknown_args)
        except cli.Problem as problem:
            self.die(str(problem))

    def _product(self):
        """The product ID, if one of the workspace's projects is a product's repository."""
        found = []
        for project in self.manifest.get_projects([]):
            file = Path(project.abspath or "") / "product.json"
            if file.is_file():
                found.append(cli.json.loads(file.read_text())["product_id"])
        return found[0] if len(found) == 1 else None
