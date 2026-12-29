#!/usr/bin/env python3
"""Unified multi-board isolated build entry point for lilygobox-espidf.

Each board builds inside its own completely isolated wrapper ESP-IDF project:

    builds/<board-name>/
        project/                # Minimal generated PROJECT_DIR
            CMakeLists.txt      # Points EXTRA_COMPONENT_DIRS to repo's main/
            partitions_*.csv    # Synced from repo root when changed
            sdkconfig           # Per-board sdkconfig
            sdkconfig.override  # Optional temporary CLI overrides
            dependencies.lock   # Per-board Component Manager lock file
            managed_components/ # Per-board managed components (no links!)
        build/                  # Per-board build outputs & Ninja cache

Because nothing is shared or rewritten in the repository root during builds
(aside from optional single-board .clangd sync), boards can be switched
instantly without losing caches and even built concurrently in separate
terminals.

Examples:
    python build.py list
    python build.py t-display-p4-air
    python build.py t-display-p4-v2 flash monitor -p COM16
    python build.py t-display-p4-v1 --merge
    python build.py all --merge
    python build.py t-display-p4-v2 --channel beta --camera sc2336 --version 1.2.5
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path


PROJECT_DIR = Path(__file__).resolve().parent
ROOT_CMAKE = PROJECT_DIR / "CMakeLists.txt"
MAIN_COMPONENT_DIR = PROJECT_DIR / "main"
BOARDS_DIR = PROJECT_DIR / "boards"
BOARDS_FILE = BOARDS_DIR / "boards.json"
DEFAULT_BUILD_ROOT = PROJECT_DIR / "builds"
DEFAULT_DIST_DIR = PROJECT_DIR / "dist"
MERGE_SCRIPT = PROJECT_DIR / "espidf_merge_firmware.py"
CLANGD_FILE = PROJECT_DIR / ".clangd"

WRAPPER_PROJECT_NAME = "project"
WRAPPER_BUILD_NAME = "build"
HASH_FILE_NAME = ".defaults.sha256"
OVERRIDE_FILE_NAME = "sdkconfig.override"

PORT_ACTIONS = {"flash", "monitor", "erase-flash", "erase_flash", "app-flash"}
BAUD_ACTIONS = {"flash", "erase-flash", "erase_flash", "app-flash"}
INTERACTIVE_ACTIONS = {"flash", "monitor", "menuconfig", "erase-flash", "erase_flash", "app-flash"}
BUILD_OUTPUT_ACTIONS = {"build", "app", "flash", "all"}

CHANNEL_CONFIG_MAP = {
    "alpha": "CONFIG_LILYGO_BOX_RELEASE_CHANNEL_ALPHA=y",
    "beta": "CONFIG_LILYGO_BOX_RELEASE_CHANNEL_BETA=y",
    "stable": "CONFIG_LILYGO_BOX_RELEASE_CHANNEL_STABLE=y",
}

LOG_LEVEL_CONFIG_MAP = {
    "debug": "CONFIG_LILYGO_BOX_LOG_LEVEL_DEBUG=y",
    "info": "CONFIG_LILYGO_BOX_LOG_LEVEL_INFO=y",
    "warning": "CONFIG_LILYGO_BOX_LOG_LEVEL_WARNING=y",
    "error": "CONFIG_LILYGO_BOX_LOG_LEVEL_ERROR=y",
    "none": "CONFIG_LILYGO_BOX_LOG_LEVEL_NONE=y",
}

CAMERA_CONFIG_MAP = {
    "sc2336": "CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_SC2336=y",
    "ov2710": "CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV2710=y",
    "ov5645": "CONFIG_LILYGO_DEVICE_DRIVER_CAMERA_TYPE_OV5645=y",
}

SCREEN_FORMAT_CONFIG_MAP = {
    "rgb565": "CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB565=y",
    "rgb888": "CONFIG_LILYGO_DEVICE_DRIVER_SCREEN_PIXEL_FORMAT_RGB888=y",
}

DEFAULT_PROJECT_VER_FALLBACK = "1.2.4"


@dataclass(frozen=True)
class BoardConfig:
    key: str
    name: str
    target: str
    defaults: tuple[Path, ...]
    aliases: tuple[str, ...]
    description: str


def resolve_path(path: Path) -> Path:
    if path.is_absolute():
        return path.resolve()
    return (Path.cwd() / path).resolve()


def format_command(command: list[str]) -> str:
    if sys.platform == "win32":
        return subprocess.list2cmdline(command)
    return " ".join(shlex.quote(part) for part in command)


def board_paths(build_root: Path, board: BoardConfig) -> tuple[Path, Path, Path]:
    """Return (board_root, wrapper_project_dir, cmake_build_dir)."""
    board_root = (build_root / board.name).resolve()
    return (
        board_root,
        board_root / WRAPPER_PROJECT_NAME,
        board_root / WRAPPER_BUILD_NAME,
    )


def read_root_project_meta() -> tuple[str, str]:
    """Extract default PROJECT_VER and project() name from repo CMakeLists.txt."""
    project_ver = DEFAULT_PROJECT_VER_FALLBACK
    project_name = PROJECT_DIR.name
    if not ROOT_CMAKE.is_file():
        return project_ver, project_name

    text = ROOT_CMAKE.read_text(encoding="utf-8")
    ver_match = re.search(r'set\s*\(\s*PROJECT_VER\s+"([^"]+)"\s*\)', text)
    if ver_match:
        project_ver = ver_match.group(1)
    name_match = re.search(r'project\s*\(\s*([^\s\)]+)\s*\)', text)
    if name_match:
        project_name = name_match.group(1)
    return project_ver, project_name


def write_if_changed(path: Path, data: bytes) -> bool:
    if path.is_file() and path.read_bytes() == data:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return True


def sync_wrapper_project(wrapper_dir: Path, *, dry_run: bool) -> None:
    """Create/update minimal wrapper CMakeLists.txt and partition CSV files."""
    if not MAIN_COMPONENT_DIR.is_dir():
        raise SystemExit(f"Missing main component directory: {MAIN_COMPONENT_DIR}")

    project_ver, project_name = read_root_project_meta()
    repo_root_cmake = PROJECT_DIR.resolve().as_posix()
    main_dir_cmake = MAIN_COMPONENT_DIR.resolve().as_posix()
    wrapper_cmake = (
        "# Auto-generated by build.py — do not edit manually.\n"
        "cmake_minimum_required(VERSION 3.16)\n"
        "\n"
        "if(NOT DEFINED PROJECT_VER)\n"
        f'    set(PROJECT_VER "{project_ver}")\n'
        "endif()\n"
        "\n"
        f'set(EXTRA_COMPONENT_DIRS "{main_dir_cmake}")\n'
        "\n"
        "include($ENV{IDF_PATH}/tools/cmake/project.cmake)\n"
        "\n"
        "# Mirror ESP-IDF's CONFIG_COMPILER_HIDE_PATHS_MACROS for repo sources so\n"
        "# __FILE__/assert strings do not keep full absolute paths in the .bin.\n"
        f'idf_build_set_property(COMPILE_OPTIONS "-fmacro-prefix-map={repo_root_cmake}=." APPEND)\n'
        "\n"
        f"project({project_name})\n"
    )
    if not dry_run:
        write_if_changed(wrapper_dir / "CMakeLists.txt", wrapper_cmake.encode("utf-8"))
        for csv_path in sorted(PROJECT_DIR.glob("partitions*.csv")):
            write_if_changed(wrapper_dir / csv_path.name, csv_path.read_bytes())


def load_boards(boards_file: Path = BOARDS_FILE) -> dict[str, BoardConfig]:
    try:
        with boards_file.open("r", encoding="utf-8") as file:
            raw = json.load(file)
    except FileNotFoundError as exc:
        raise SystemExit(f"Board registry not found: {boards_file}") from exc
    except json.JSONDecodeError as exc:
        raise SystemExit(f"Invalid JSON in {boards_file}: {exc}") from exc

    if not isinstance(raw, dict) or not raw:
        raise SystemExit(f"Invalid {boards_file}: expected a non-empty JSON object.")

    boards: dict[str, BoardConfig] = {}
    for key, entry in raw.items():
        if not isinstance(entry, dict):
            raise SystemExit(f"Invalid board entry '{key}' in {boards_file}.")
        name = str(entry.get("name") or key).strip()
        target = str(entry.get("target") or "").strip()
        defaults_raw = entry.get("defaults")
        if not target or not isinstance(defaults_raw, list) or not defaults_raw:
            raise SystemExit(
                f"Invalid board entry '{key}': 'target' and non-empty 'defaults' are required."
            )
        defaults = tuple((PROJECT_DIR / str(item)).resolve() for item in defaults_raw)
        aliases_raw = entry.get("aliases") or []
        aliases = tuple(str(item).strip() for item in aliases_raw if str(item).strip())
        description = str(entry.get("description") or "").strip()
        boards[key] = BoardConfig(
            key=key,
            name=name,
            target=target,
            defaults=defaults,
            aliases=aliases,
            description=description,
        )
    return boards


def resolve_board_selection(
    selector: str, boards: dict[str, BoardConfig]
) -> list[BoardConfig]:
    normalized = selector.strip().lower()
    if normalized == "all":
        return list(boards.values())

    for board in boards.values():
        candidates = {board.key.lower(), board.name.lower()}
        candidates.update(alias.lower() for alias in board.aliases)
        if normalized in candidates:
            return [board]

    valid = ", ".join(boards.keys())
    raise SystemExit(
        f"Unknown board '{selector}'. Available boards: {valid}, all\n"
        "Run 'python build.py list' to inspect board configurations."
    )


def print_boards(boards: dict[str, BoardConfig], build_root: Path) -> None:
    print(f"Board registry: {BOARDS_FILE}")
    print(f"Build root:     {build_root}")
    print()
    print(f"{'BOARD':<18} {'TARGET':<10} {'CACHE':<8} DESCRIPTION")
    print("-" * 80)
    for board in boards.values():
        _, _, build_dir = board_paths(build_root, board)
        cached = "yes" if (build_dir / "build.ninja").is_file() else "no"
        print(
            f"{board.name:<18} {board.target:<10} {cached:<8} {board.description}"
        )
        if board.aliases:
            print(f"           aliases: {', '.join(board.aliases)}")
        defaults_rel = [str(path.relative_to(PROJECT_DIR)).replace("\\", "/") for path in board.defaults]
        print(f"           defaults: {', '.join(defaults_rel)}")


def find_idf_py_command(explicit: Path | None) -> list[str]:
    if explicit is not None:
        idf_py = resolve_path(explicit)
        if not idf_py.is_file():
            raise SystemExit(f"Specified idf.py does not exist: {idf_py}")
        if idf_py.suffix.lower() == ".py":
            return [sys.executable, str(idf_py)]
        return [str(idf_py)]

    idf_path = os.environ.get("IDF_PATH")
    if idf_path:
        candidate = Path(idf_path) / "tools" / "idf.py"
        if candidate.is_file():
            return [sys.executable, str(candidate)]

    found = shutil.which("idf.py")
    if found:
        if found.lower().endswith(".py"):
            return [sys.executable, found]
        return [found]

    raise SystemExit(
        "Unable to locate idf.py.\n"
        "Please open an ESP-IDF terminal (or source export.bat / export.ps1 / export.sh), "
        "or pass --idf-py <path-to-idf.py>."
    )


def build_override_lines(args: argparse.Namespace) -> list[str]:
    lines: list[str] = []
    if args.channel:
        lines.append(CHANNEL_CONFIG_MAP[args.channel])
    if args.log_level:
        lines.append(LOG_LEVEL_CONFIG_MAP[args.log_level])
    if args.camera:
        lines.append(CAMERA_CONFIG_MAP[args.camera])
    if args.screen_format:
        lines.append(SCREEN_FORMAT_CONFIG_MAP[args.screen_format])
    return lines


def compute_config_hash(board: BoardConfig, override_lines: list[str]) -> str:
    hasher = hashlib.sha256()
    hasher.update(f"target:{board.target}\n".encode("utf-8"))
    for path in board.defaults:
        if not path.is_file():
            raise SystemExit(f"Missing defaults file for board '{board.key}': {path}")
        rel = path.relative_to(PROJECT_DIR).as_posix()
        hasher.update(f"file:{rel}\n".encode("utf-8"))
        hasher.update(path.read_bytes())
        hasher.update(b"\n")
    if override_lines:
        hasher.update(b"overrides:\n")
        for line in override_lines:
            hasher.update(f"{line}\n".encode("utf-8"))
    return hasher.hexdigest()


def sync_clangd(build_dir: Path, dry_run: bool) -> None:
    try:
        rel_build_dir = build_dir.resolve().relative_to(PROJECT_DIR).as_posix()
    except ValueError:
        rel_build_dir = build_dir.resolve().as_posix()

    content = (
        "CompileFlags:\n"
        "    Remove: [-f*, -m*]\n"
        f"    CompilationDatabase: {rel_build_dir}\n"
    )
    print(f"[clangd] CompilationDatabase -> {rel_build_dir}")
    if not dry_run:
        CLANGD_FILE.write_text(content, encoding="utf-8")


def prepare_sdkconfig_state(
    board: BoardConfig,
    board_root: Path,
    wrapper_dir: Path,
    override_lines: list[str],
    *,
    force_sdkconfig: bool,
    keep_sdkconfig: bool,
    dry_run: bool,
) -> tuple[list[Path], str, bool]:
    defaults_chain = list(board.defaults)
    override_file = wrapper_dir / OVERRIDE_FILE_NAME
    sdkconfig_path = wrapper_dir / "sdkconfig"
    sdkconfig_old_path = wrapper_dir / "sdkconfig.old"
    hash_file = board_root / HASH_FILE_NAME

    current_hash = compute_config_hash(board, override_lines)
    previous_hash = hash_file.read_text(encoding="utf-8").strip() if hash_file.is_file() else None
    config_changed = previous_hash is not None and previous_hash != current_hash

    if override_lines:
        defaults_chain.append(override_file)

    should_regenerate = force_sdkconfig or (config_changed and not keep_sdkconfig)
    if should_regenerate:
        reason = "--force-sdkconfig" if force_sdkconfig else "defaults/override changed"
        print(f"[{board.key}] Regenerating sdkconfig ({reason}); keeping object cache.")
        if not dry_run:
            if sdkconfig_path.exists():
                sdkconfig_path.unlink()
            if sdkconfig_old_path.exists():
                sdkconfig_old_path.unlink()
    elif config_changed and keep_sdkconfig:
        print(
            f"[{board.key}] Warning: defaults changed, but --keep-sdkconfig was set; "
            "keeping existing sdkconfig."
        )

    if not dry_run:
        wrapper_dir.mkdir(parents=True, exist_ok=True)
        if override_lines:
            override_text = (
                "# Auto-generated by build.py from CLI overrides.\n"
                + "\n".join(override_lines)
                + "\n"
            )
            write_if_changed(override_file, override_text.encode("utf-8"))
        elif override_file.exists():
            override_file.unlink()

    return defaults_chain, current_hash, should_regenerate


def build_idf_env(board: BoardConfig) -> dict[str, str]:
    env = os.environ.copy()
    env_target = env.get("IDF_TARGET")
    if env_target and env_target != board.target:
        print(
            f"[{board.key}] Overriding env IDF_TARGET '{env_target}' -> '{board.target}' "
            "for this build."
        )
    env["IDF_TARGET"] = board.target
    env.pop("SDKCONFIG", None)
    env.pop("SDKCONFIG_DEFAULTS", None)
    return env


def run_command(
    command: list[str],
    *,
    cwd: Path,
    dry_run: bool,
    env: dict[str, str] | None = None,
) -> int:
    print(f"  > {format_command(command)}")
    if dry_run:
        return 0
    sys.stdout.flush()
    result = subprocess.run(command, cwd=cwd, env=env, check=False)
    return result.returncode


def run_merge(
    board: BoardConfig,
    build_dir: Path,
    dist_dir: Path,
    *,
    no_fill: bool,
    dry_run: bool,
) -> tuple[int, Path]:
    if not MERGE_SCRIPT.is_file():
        raise SystemExit(f"Merge script not found: {MERGE_SCRIPT}")

    timestamp = datetime.now().strftime("%Y%m%d%H%M")
    output_path = dist_dir / f"[{board.name}]_firmware_{timestamp}.bin"
    command = [
        sys.executable,
        str(MERGE_SCRIPT),
        "-B",
        str(build_dir),
        "--name",
        board.name,
        "-o",
        str(output_path),
    ]
    if no_fill:
        command.append("--no-fill")
    if dry_run:
        command.append("--dry-run")

    print(f"[{board.key}] Merging firmware -> {output_path}")
    code = run_command(command, cwd=PROJECT_DIR, dry_run=dry_run)
    return code, output_path


def run_board(
    board: BoardConfig,
    actions: list[str],
    extra_idf_args: list[str],
    args: argparse.Namespace,
    *,
    build_root: Path,
    dist_dir: Path,
    override_lines: list[str],
    idf_cmd_base: list[str] | None,
    sync_clangd_enabled: bool,
) -> tuple[bool, float, Path | None]:
    start = time.monotonic()
    board_root, wrapper_dir, build_dir = board_paths(build_root, board)
    sdkconfig_path = wrapper_dir / "sdkconfig"
    lock_file_path = wrapper_dir / "dependencies.lock"
    managed_dir = wrapper_dir / "managed_components"
    hash_file = board_root / HASH_FILE_NAME
    merged_output: Path | None = None

    print()
    print(f"=== [{board.key}] {board.description} ===")
    print(f"Project:   {wrapper_dir}")
    print(f"Build dir: {build_dir}")
    print(f"Target:    {board.target}")
    print(f"Actions:   {' '.join(actions)}")

    if actions == ["fullclean"]:
        if board_root.exists():
            print(f"[{board.key}] Removing {board_root}")
            if not args.dry_run:
                shutil.rmtree(board_root)
        else:
            print(f"[{board.key}] Already clean: {board_root}")
        return True, time.monotonic() - start, None

    idf_env = build_idf_env(board)

    if actions == ["clean"]:
        if not build_dir.exists():
            print(f"[{board.key}] Build directory does not exist yet: {build_dir}")
            return True, time.monotonic() - start, None
        sync_wrapper_project(wrapper_dir, dry_run=args.dry_run)
        cmd_base = idf_cmd_base if idf_cmd_base is not None else find_idf_py_command(args.idf_py)
        command = [*cmd_base, "-B", str(build_dir), "clean", *extra_idf_args]
        code = run_command(command, cwd=wrapper_dir, dry_run=args.dry_run, env=idf_env)
        return code == 0, time.monotonic() - start, None

    # Support fullclean mixed with build actions: e.g. `fullclean build`
    idf_actions: list[str] = []
    for action in actions:
        if action == "fullclean":
            if board_root.exists():
                print(f"[{board.key}] Removing {board_root}")
                if not args.dry_run:
                    shutil.rmtree(board_root)
            continue
        idf_actions.append(action)

    # Validate defaults early even in dry-run mode.
    defaults_chain, config_hash, _ = prepare_sdkconfig_state(
        board,
        board_root,
        wrapper_dir,
        override_lines,
        force_sdkconfig=args.force_sdkconfig,
        keep_sdkconfig=args.keep_sdkconfig,
        dry_run=args.dry_run,
    )
    sync_wrapper_project(wrapper_dir, dry_run=args.dry_run)
    defaults_arg = ";".join(path.as_posix() for path in defaults_chain)

    print(f"SDKCONFIG: {sdkconfig_path}")
    print(f"LOCKFILE:  {lock_file_path}")
    print(f"MANAGED:   {managed_dir}")
    print(f"DEFAULTS:  {defaults_arg}")
    if args.version:
        print(f"VERSION:   {args.version}")

    if idf_cmd_base is None:
        idf_cmd_base = find_idf_py_command(args.idf_py)

    command = [
        *idf_cmd_base,
        "-B",
        str(build_dir),
        "-D",
        f"IDF_TARGET={board.target}",
        "-D",
        f"SDKCONFIG={sdkconfig_path.as_posix()}",
        "-D",
        f"SDKCONFIG_DEFAULTS={defaults_arg}",
    ]
    if args.version:
        command.extend(["-D", f"PROJECT_VER={args.version}"])

    if args.port and any(action in PORT_ACTIONS for action in idf_actions):
        command.extend(["-p", args.port])
    if args.baud and any(action in BAUD_ACTIONS for action in idf_actions):
        command.extend(["-b", str(args.baud)])

    command.extend(idf_actions)
    command.extend(extra_idf_args)

    code = run_command(command, cwd=wrapper_dir, dry_run=args.dry_run, env=idf_env)
    if code != 0:
        print(f"[{board.key}] FAILED with exit code {code}")
        return False, time.monotonic() - start, None

    if not args.dry_run and not args.keep_sdkconfig:
        board_root.mkdir(parents=True, exist_ok=True)
        hash_file.write_text(f"{config_hash}\n", encoding="utf-8")

    if sync_clangd_enabled and not all(action in {"clean", "fullclean"} for action in actions):
        sync_clangd(build_dir, args.dry_run)

    if args.merge:
        if not any(action in BUILD_OUTPUT_ACTIONS for action in idf_actions):
            print(
                f"[{board.key}] Note: --merge requested without a build action; "
                "merging existing build artifacts."
            )
        merge_code, merged_output = run_merge(
            board,
            build_dir,
            dist_dir,
            no_fill=args.no_fill,
            dry_run=args.dry_run,
        )
        if merge_code != 0:
            print(f"[{board.key}] Merge FAILED with exit code {merge_code}")
            return False, time.monotonic() - start, None

    return True, time.monotonic() - start, merged_output


def split_extra_args(argv: list[str]) -> tuple[list[str], list[str]]:
    if "--" not in argv:
        return argv, []
    idx = argv.index("--")
    return argv[:idx], argv[idx + 1 :]


def parse_args(argv: list[str]) -> tuple[argparse.Namespace, list[str]]:
    main_argv, extra_idf_args = split_extra_args(argv)
    parser = argparse.ArgumentParser(
        prog="python build.py",
        description=(
            "Build, flash, monitor, clean, or merge lilygobox-espidf firmware "
            "using fully isolated per-board wrapper projects."
        ),
        epilog=(
            "Examples:\n"
            "  python build.py list\n"
            "  python build.py t-display-p4-air\n"
            "  python build.py t-display-p4-v2 flash monitor -p COM16\n"
            "  python build.py t-display-p4-v1 --merge\n"
            "  python build.py all --merge\n"
            "  python build.py t-display-p4-v2 menuconfig\n"
            "  python build.py t-display-p4-air fullclean\n"
            "  python build.py t-display-p4-v2 --channel beta --camera sc2336 --version 1.2.5\n"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "target",
        help=(
            "Board name (e.g. t-display-p4-v1, t-display-p4-v2, "
            "t-display-p4-air, t-glasses-p4), 'all', or 'list'."
        ),
    )
    parser.add_argument(
        "actions",
        nargs="*",
        help=(
            "idf.py actions to run (default: build). Examples: build, reconfigure, "
            "flash, monitor, menuconfig, size, clean, fullclean."
        ),
    )
    parser.add_argument(
        "-p",
        "--port",
        help="Serial port for flash/monitor/erase-flash (e.g. COM16 or /dev/ttyUSB0).",
    )
    parser.add_argument(
        "-b",
        "--baud",
        type=int,
        help="Flash baud rate passed to idf.py.",
    )
    parser.add_argument(
        "--merge",
        action="store_true",
        help="Run espidf_merge_firmware.py after the action to emit a 0x0 image in dist/.",
    )
    parser.add_argument(
        "--no-fill",
        action="store_true",
        help="Pass --no-fill to espidf_merge_firmware.py when --merge is enabled.",
    )
    parser.add_argument(
        "--channel",
        choices=tuple(CHANNEL_CONFIG_MAP.keys()),
        help="Temporarily override release channel via sdkconfig.override.",
    )
    parser.add_argument(
        "--log-level",
        choices=tuple(LOG_LEVEL_CONFIG_MAP.keys()),
        help="Temporarily override LilygoBox log level via sdkconfig.override.",
    )
    parser.add_argument(
        "--camera",
        choices=tuple(CAMERA_CONFIG_MAP.keys()),
        help="Temporarily override camera sensor type via sdkconfig.override.",
    )
    parser.add_argument(
        "--screen-format",
        choices=tuple(SCREEN_FORMAT_CONFIG_MAP.keys()),
        help="Temporarily override screen pixel format via sdkconfig.override.",
    )
    parser.add_argument(
        "--version",
        help="Override PROJECT_VER passed to CMake (e.g. 1.2.5 or 1.2.5-beta.1).",
    )
    parser.add_argument(
        "--force-sdkconfig",
        action="store_true",
        help="Delete the board's sdkconfig so it regenerates from defaults (keeps .o cache).",
    )
    parser.add_argument(
        "--keep-sdkconfig",
        action="store_true",
        help="Never auto-delete sdkconfig even if defaults files changed.",
    )
    parser.add_argument(
        "--build-root",
        type=Path,
        default=DEFAULT_BUILD_ROOT,
        help="Root directory for isolated board folders (default: builds/).",
    )
    parser.add_argument(
        "--dist-dir",
        type=Path,
        default=DEFAULT_DIST_DIR,
        help="Output directory for merged firmware images (default: dist/).",
    )
    parser.add_argument(
        "--no-clangd",
        action="store_true",
        help="Do not update .clangd CompilationDatabase after single-board runs.",
    )
    parser.add_argument(
        "--idf-py",
        type=Path,
        help="Explicit path to idf.py when ESP-IDF environment is not activated.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print resolved configs and commands without executing them.",
    )
    return parser.parse_args(main_argv), extra_idf_args


def main(argv: list[str] | None = None) -> int:
    args, extra_idf_args = parse_args(sys.argv[1:] if argv is None else argv)
    boards = load_boards()
    build_root = resolve_path(args.build_root)
    dist_dir = resolve_path(args.dist_dir)

    if args.target.strip().lower() == "list":
        print_boards(boards, build_root)
        return 0

    if args.force_sdkconfig and args.keep_sdkconfig:
        raise SystemExit("Cannot combine --force-sdkconfig and --keep-sdkconfig.")

    selected = resolve_board_selection(args.target, boards)
    actions = args.actions if args.actions else ["build"]

    if len(selected) > 1:
        bad = [action for action in actions if action in INTERACTIVE_ACTIONS]
        if bad:
            raise SystemExit(
                f"Action(s) {', '.join(bad)} cannot be used with 'all'. "
                "Specify a single board instead."
            )

    override_lines = build_override_lines(args)
    if not any(action in BUILD_OUTPUT_ACTIONS for action in actions):
        sync_clangd_enabled = not args.no_clangd and len(selected) == 1 and any(
            action in {"reconfigure", "menuconfig"} for action in actions
        )
    else:
        sync_clangd_enabled = not args.no_clangd and len(selected) == 1

    # In dry-run or pure fullclean mode, allow running outside an ESP-IDF terminal.
    idf_cmd_base: list[str] | None
    if actions == ["fullclean"]:
        idf_cmd_base = None
    elif args.dry_run:
        try:
            idf_cmd_base = find_idf_py_command(args.idf_py)
        except SystemExit:
            idf_cmd_base = ["idf.py"]
    else:
        idf_cmd_base = find_idf_py_command(args.idf_py)

    results: list[tuple[BoardConfig, bool, float, Path | None]] = []
    for board in selected:
        ok, elapsed, merged_output = run_board(
            board,
            actions,
            extra_idf_args,
            args,
            build_root=build_root,
            dist_dir=dist_dir,
            override_lines=override_lines,
            idf_cmd_base=idf_cmd_base,
            sync_clangd_enabled=sync_clangd_enabled,
        )
        results.append((board, ok, elapsed, merged_output))
        if not ok and len(selected) == 1:
            return 1

    if len(selected) > 1:
        print()
        print("=== Summary ===")
        for board, ok, elapsed, merged_output in results:
            status = "PASS" if ok else "FAIL"
            extra = f" -> {merged_output}" if merged_output else ""
            print(f"  [{status}] {board.name:<18} {elapsed:6.1f}s{extra}")

    return 0 if all(ok for _, ok, _, _ in results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
