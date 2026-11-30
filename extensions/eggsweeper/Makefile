PROJ_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))

EXT_NAME=eggsweeper
EXT_CONFIG=${PROJ_DIR}extension_config.cmake

include extension-ci-tools/makefiles/duckdb_extension.Makefile

# test_rules.py loads the extension file into the duckdb 2.0.1 package, which takes it only from a build that
# reports itself as that release: OVERRIDE_GIT_DESCRIBE=v2.0.1 make release.
.PHONY: test_python
test_python:
	uv run --no-project --with duckdb==2.0.1 --with pytest --with pyte --with wcwidth pytest -q test/python
