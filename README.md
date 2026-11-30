# DuckDB extensions

A few DuckDB extensions, and the extension repository that serves them: this GitHub repository builds each
extension for the common platforms, signs it, and publishes it on GitHub Pages, where DuckDB installs it from.

| Extension | What it is |
| --- | --- |
| [eggsweeper](extensions/eggsweeper) | Minesweeper with eggs, played in the DuckDB CLI, with DuckDB as the game engine. |

## Installing an extension

This needs DuckDB 2.0 or later. Register the repository once; `extras` is the name you give it:

```sql
SET allow_extension_repositories = 'allowed';
CREATE EXTENSION REPOSITORY IF NOT EXISTS extras WITH PREFIX 'https://evertlammerts.github.io/duckdb-extensions';
```

DuckDB answers with the fingerprint of the key that signs the extensions here. It should be:

```
sha256:fc61358771169f75bbeab30fb41313cc7b760de3f29a44e01797cbe89df0e33b
```

Then:

```sql
INSTALL AND LOAD eggsweeper FROM extras;
```

In later sessions `LOAD eggsweeper FROM extras;` is enough. No flag for unsigned extensions is needed.

An extension is built for one DuckDB version and one platform, so it installs only into a DuckDB version it was
published for. The [repository's page](https://evertlammerts.github.io/duckdb-extensions) lists which versions
and platforms those are.

## How an extension is released

Every extension has a directory under `extensions/` and a workflow of its own in `.github/workflows/`. Pushing a
tag `<extension>/v<major>.<minor>.<patch>`, for example `eggsweeper/v0.1.0`, starts that workflow:

1. It builds the extension with DuckDB's own extension build workflow, for Linux and macOS on x86_64 and arm64,
   and runs the extension's SQL tests on each, except on macOS x86_64, which is built on an arm64 machine. It
   also builds it for DuckDB-Wasm, the DuckDB that runs in a browser (the platforms `wasm_eh` and
   `wasm_threads`); nothing tests those builds.
   An extension's workflow can add tests of its own after the build: eggsweeper's plays the game in a terminal,
   on Linux and on macOS, in the released DuckDB CLI.
2. It signs each build with the repository's key and adds it to the branch `gh-pages` as
   `<duckdb version>/<platform>/<extension>.duckdb_extension.gz`, next to what is already there. A build for
   DuckDB-Wasm is added as it is, as `<extension>.duckdb_extension.wasm`.
3. Before it pushes, it installs the signed Linux x86_64 build from that tree with the released DuckDB CLI.
   DuckDB refuses a file whose signature, DuckDB version or platform is wrong, so a release that is signed
   wrongly stops here. The other platforms are signed by the same steps but not installed.

Started by hand from the Actions tab, the workflow only builds and tests, whatever it is started on.

Releases are published one at a time. When several tags are pushed within minutes, GitHub may cancel a
publication that was waiting its turn; run that job again.

## Setting up a copy of this repository

- **The signing key.** Make an RSA 2048 key outside the repository and store the contents of the file as the
  repository secret `EXTENSION_SIGNING_KEY` (Settings, Secrets and variables, Actions). Keep the file somewhere
  safe: whoever has it can publish extensions that DuckDB will trust for this repository.

  ```sh
  openssl genrsa -out ~/duckdb-extensions-signing-key.pem 2048
  openssl pkey -in ~/duckdb-extensions-signing-key.pem -pubout -outform DER | openssl dgst -sha256
  ```

  The second command prints the fingerprint; write it into "Installing an extension" above, so that people can
  compare it with what DuckDB shows them. The public half of the key is published with the extensions, in
  `.well-known/duckdb-extension-repo.json`.

  There is one key. DuckDB remembers it when someone registers the repository, so after a change of key every
  extension has to be released again, and everyone has to drop the repository and register it again.
- **GitHub Pages.** After the first release has made the branch `gh-pages`, serve it: Settings, Pages, deploy
  from the branch `gh-pages`, folder `/`.

## Adding an extension

1. Put its tree in `extensions/<name>/`, laid out like DuckDB's
   [extension template](https://github.com/duckdb/extension-template) without the two submodules: the build
   fetches DuckDB and the build tools itself.
2. Copy `.github/workflows/eggsweeper.yml` to `<name>.yml` and replace the name in it. The DuckDB version and
   the branch of the build tools it is built with are in that file.
3. Add it to the table above, and tag `<name>/v<version>`.

## Trying the publishing steps on your own machine

`scripts/assemble_repository.sh` signs builds and lays out the repository tree, and
`scripts/verify_repository.sh` installs from such a tree with a DuckDB CLI. Both say what they take when run
without arguments.
