#!/usr/bin/env bash
# Checks that DuckDB installs and loads an extension from a repository tree without the flag for unsigned
# extensions, which it does only when the signature, the DuckDB version and the platform of the file are right.
#
# usage: verify_repository.sh <site> <extension> [<duckdb>]
#
#   site       the repository tree, as assemble_repository.sh leaves it
#   extension  the name of the extension to install
#   duckdb     the DuckDB CLI to use; default: the one on the PATH
set -euo pipefail

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
	sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//' >&2
	exit 2
fi
site=$(cd "$1" && pwd)
extension=$2
duckdb=${3:-duckdb}

# DuckDB keeps repositories and installed extensions under the home directory; a check must not leave any there.
home=$(mktemp -d)
trap 'rm -rf "$home"' EXIT

loaded=$(HOME=$home "$duckdb" -csv -noheader -c "
SET allow_extension_repositories = 'allowed';
CREATE EXTENSION REPOSITORY checked WITH PREFIX '${site//\'/\'\'}';
INSTALL AND LOAD $extension FROM checked;
SELECT 'loaded ' || extension_name || ' from ' || installed_from
FROM duckdb_extensions()
WHERE extension_name = '$extension' AND loaded;" | tail -n 1)

if [ "$loaded" != "loaded $extension from checked" ]; then
	echo "DuckDB did not load $extension from $site" >&2
	exit 1
fi
echo "$loaded"
