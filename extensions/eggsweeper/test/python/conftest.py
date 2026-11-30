"""Where the tests find what they test: the built extension file, and a DuckDB CLI to load it into.

By default the CLI is the one built next to the extension. EGGSWEEPER_CLI names another DuckDB CLI of the same
version, such as a released one, and EGGSWEEPER_EXTENSION another extension file.
"""

import os
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
EXTENSION = Path(
    os.environ.get("EGGSWEEPER_EXTENSION", ROOT / "build/release/extension/eggsweeper/eggsweeper.duckdb_extension")
)
CLI = Path(os.environ.get("EGGSWEEPER_CLI", ROOT / "build/release/duckdb"))


@pytest.fixture(scope="session")
def extension():
    if not EXTENSION.exists():
        pytest.skip(f"no extension at {EXTENSION}: build it first, or set EGGSWEEPER_EXTENSION")
    return EXTENSION


@pytest.fixture(scope="session")
def cli(extension):
    """The command that starts the CLI with the extension file loaded, which a built file needs -unsigned for."""
    if not CLI.exists():
        pytest.skip(f"no DuckDB CLI at {CLI}: build it first, or set EGGSWEEPER_CLI")
    return [str(CLI), "-unsigned", "-cmd", f"LOAD '{extension}'"]
