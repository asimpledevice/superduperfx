"""Self-contained ROM-to-source front end for snesrecomp."""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import sys


def resource_root() -> pathlib.Path:
    frozen = getattr(sys, "_MEIPASS", None)
    return pathlib.Path(frozen).resolve() if frozen else pathlib.Path(__file__).resolve().parent


ROOT = resource_root()
os.environ["SNESRECOMP_ROOT"] = str(ROOT)
for path in (ROOT, ROOT / "recompiler", ROOT / "tools"):
    value = str(path)
    if value not in sys.path:
        sys.path.insert(0, value)

# generate / verify-rom are the documented headless contract
# (tools/sdk_generate.py): one JSON object per line on stdout, exit 3 on a
# ROM digest mismatch. tools/sdk_generate.py is that contract's only
# implementation -- this front end must not grow a second one, because the copy
# that lived here shipped without --json-progress and every launcher-driven
# rebuild died with "unrecognized arguments: --json-progress" (exit 2).
from tools.sdk_generate import (  # noqa: E402
    EXIT_ERROR,
    add_generate_parser,
    add_verify_parser,
)
from tools.sdk_progress import ProgressReporter  # noqa: E402


ROM_SUFFIXES = (".sfc", ".smc")


def resolve_project_rom(project_root: pathlib.Path, names: list[str],
                        explicit: str | None = None) -> pathlib.Path:
    """The ROM a scaffolded project generates from, or raise ValueError.

    Order: an explicit path, then SNESRECOMP_ROM, then a known filename at
    the project root, then the project's rom.cfg -- the path the setup
    wizard recorded (and the build stages beside the executable for the
    launcher). One resolver here, so a project's regen script does not carry
    its own copy of the search to fall behind.
    """
    def accept(value: str, source: str) -> pathlib.Path:
        path = pathlib.Path(value)
        # The wizard records a Windows path (C:/...). An MSYS/Cygwin Python
        # opens it fine but does not call it absolute, so never join a
        # drive-letter path onto the project root.
        if not path.is_absolute() and not re.match(r"[A-Za-z]:[\\/]", value):
            path = project_root / path
        if not path.is_file():
            raise ValueError(f"{source} names a ROM that does not exist: {value}")
        return path

    if explicit:
        return accept(explicit, "--rom")
    env = os.environ.get("SNESRECOMP_ROM", "")
    if env:
        return accept(env, "SNESRECOMP_ROM")
    for name in names:
        if (project_root / name).is_file():
            return project_root / name
    cache = project_root / "rom.cfg"
    if cache.is_file():
        lines = cache.read_text(encoding="utf-8").splitlines()
        if lines and lines[0].strip():
            return accept(lines[0].strip(), str(cache))
    raise ValueError("no ROM found")


def resolve_rom_command(arguments: argparse.Namespace) -> int:
    print(resolve_project_rom(pathlib.Path(arguments.project_root).resolve(),
                              arguments.name or [], arguments.rom))
    return 0


def resolve_analyzer(backend: str) -> str:
    """Point the emitter at the native analyzer, the only analyzer there is.

    Packaged builds ship the binary beside this file, so it is named here
    rather than left to the emitter's repo-relative lookup. A source checkout
    is left to the emitter, which builds the binary when it is missing and
    rebuilds it when it was built from other recompiler-rs sources; naming it
    here would bypass that check. `auto` and `native` both mean native;
    `python` names the retired analyzer.
    """
    if backend == "python":
        raise RuntimeError(
            "the Python analyzer was retired; the native analyzer is the "
            "only one (drop --analysis-backend python)")
    analyzer = ROOT / "recompiler-rs" / "target" / "release" / (
        "snesrecomp-analyze.exe" if os.name == "nt" else "snesrecomp-analyze")
    if getattr(sys, "_MEIPASS", None) and analyzer.is_file():
        os.environ["SNESRECOMP_NATIVE_ANALYZER"] = str(analyzer)
    return "native"


def parser() -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(
        prog="snesrecomp",
        description="Generate C from a SNES ROM for the N64 build (tools/v2_emit.py).")
    commands = result.add_subparsers(dest="command", required=True)
    add_generate_parser(commands)
    add_verify_parser(commands)

    resolve = commands.add_parser(
        "resolve-rom", help="print the ROM a scaffolded project generates from")
    resolve.add_argument("--project-root", required=True)
    resolve.add_argument("--rom", help="explicit ROM path (wins over everything)")
    resolve.add_argument("--name", action="append",
                         help="known ROM filename at the project root (repeatable)")
    resolve.set_defaults(handler=resolve_rom_command)

    return result


def main() -> int:
    arguments = parser().parse_args()
    handler = arguments.handler

    # The SDK commands own their own ProgressReporter and exit codes (0/1/2/3,
    # tools/sdk_generate.py).
    if arguments.command in ("generate", "verify-rom"):
        progress = ProgressReporter(
            json_progress=bool(getattr(arguments, "json_progress", False)),
        )
        if arguments.command == "generate":
            # Packaged builds ship the native analyzer beside this file, so the
            # backend is resolved here rather than left to the emitter's own
            # repo-relative lookup.
            try:
                arguments.analysis_backend = resolve_analyzer(
                    arguments.analysis_backend)
            except RuntimeError as exc:
                progress.error(str(exc), code=EXIT_ERROR)
                return EXIT_ERROR
        return handler(arguments, progress)

    try:
        return handler(arguments)
    except (OSError, RuntimeError, ValueError) as exc:
        print(f"snesrecomp: error: {exc}", file=sys.stderr)
        return EXIT_ERROR


if __name__ == "__main__":
    raise SystemExit(main())
