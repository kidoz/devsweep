alias f := format
alias fmt := format
alias fc := fmt-check
alias t := lint
alias tidy := lint

default:
    @just --list

# Format project C++ sources and headers in place.
format:
    find src tests -type f \( -name '*.cpp' -o -name '*.hpp' \) -exec clang-format -i {} +

# Check formatting without editing files.
fmt-check:
    find src tests -type f \( -name '*.cpp' -o -name '*.hpp' \) -exec clang-format --dry-run --Werror {} +

# Run clang-tidy on the C++ files enabled in a Meson build.
[positional-arguments]
lint build="out":
    #!/usr/bin/env python3
    import json
    import os
    import sys
    from pathlib import Path

    database = Path(sys.argv[1]) / "compile_commands.json"
    if not database.is_file():
        sys.exit(f"Missing {database}. Run 'meson setup {database.parent}' first.")

    compiled = {(Path(entry["directory"]) / entry["file"]).resolve()
                for entry in json.loads(database.read_text())}
    sources = sorted(str(path) for root in ("src", "tests")
                     for path in Path(root).rglob("*.cpp") if path.resolve() in compiled)
    if not sources:
        sys.exit(f"No DevSweep C++ sources found in {database}.")
    os.execvp("clang-tidy", ["clang-tidy", "-p", sys.argv[1], *sources])
