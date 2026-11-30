"""Where the tests find the build: the extension file for the duckdb package, and the CLI with the extension linked in."""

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
def cli():
    if not CLI.exists():
        pytest.skip(f"no DuckDB CLI at {CLI}: build it first, or set EGGSWEEPER_CLI")
    return CLI
