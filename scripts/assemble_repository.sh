#!/usr/bin/env bash
# Signs built extensions and adds them to an extension repository tree that DuckDB can install from.
#
# usage: assemble_repository.sh <artifacts> <site> <private key> <url>
#
#   artifacts    a directory with one directory per build, named <extension>-<duckdb version>-extension-<platform>
#                and holding <extension>.duckdb_extension, or <extension>.duckdb_extension.wasm for a platform
#                wasm_*, which is what the build workflow uploads
#   site         the repository tree; what is in it stays, unless a build replaces it
#   private key  the RSA 2048 key, in PEM, that signs the extensions
#   url          the address the tree is served at, for the index page
set -euo pipefail

if [ "$#" -ne 4 ]; then
	sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//' >&2
	exit 2
fi
artifacts=$1
site=$2
key=$3
url=${4%/}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# DuckDB checks a signature over the SHA-256 of the SHA-256 digests of the file's 1 MiB pieces, where the file is
# everything before its last 256 bytes. Those bytes hold the signature.
sign() {
	local extension=$1 signed=$2 size
	rm -rf "$work/pieces" && mkdir "$work/pieces"
	size=$(wc -c <"$extension")
	head -c "$((size - 256))" "$extension" >"$work/body"
	split -b 1048576 "$work/body" "$work/pieces/"
	for piece in "$work"/pieces/*; do
		openssl dgst -binary -sha256 "$piece"
	done >"$work/digests"
	openssl dgst -binary -sha256 "$work/digests" >"$work/hash"
	openssl pkeyutl -sign -in "$work/hash" -inkey "$key" -pkeyopt digest:sha256 -out "$work/signature"
	if [ "$(wc -c <"$work/signature")" -ne 256 ]; then
		echo "the signing key must be RSA 2048: its signature is not 256 bytes" >&2
		exit 1
	fi
	cat "$work/body" "$work/signature" >"$signed"
}

added=0
for build in "$artifacts"/*-extension-*/; do
	[ -d "$build" ] || continue
	name=$(basename "$build")
	if [[ ! $name =~ ^(.+)-(v[0-9]+\.[0-9]+\.[0-9]+)-extension-(.+)$ ]]; then
		echo "skipping $name: not <extension>-<duckdb version>-extension-<platform>" >&2
		continue
	fi
	extension=${BASH_REMATCH[1]} version=${BASH_REMATCH[2]} platform=${BASH_REMATCH[3]}
	built=$extension.duckdb_extension
	if [[ $platform == wasm_* ]]; then
		built=$built.wasm
	fi
	if [ ! -f "$build$built" ]; then
		echo "$name holds no $built" >&2
		exit 1
	fi
	mkdir -p "$site/$version/$platform"
	sign "$build$built" "$work/signed"
	if [[ $platform == wasm_* ]]; then
		# DuckDB in a browser asks for the file itself, under this name; the other platforms ask for a gzip archive.
		published=$built
		cp "$work/signed" "$site/$version/$platform/$published"
	else
		published=$built.gz
		# -n leaves the time out of the archive, so the same build gives the same file.
		gzip -9 -n <"$work/signed" >"$site/$version/$platform/$published"
	fi
	echo "added $version/$platform/$published"
	added=$((added + 1))
done
if [ "$added" -eq 0 ]; then
	echo "no build found in $artifacts" >&2
	exit 1
fi

# GitHub Pages leaves out directories that start with a dot unless this file is there.
touch "$site/.nojekyll"

public_key=$(openssl pkey -in "$key" -pubout)
fingerprint=$(openssl pkey -in "$key" -pubout -outform DER | openssl dgst -sha256 | awk '{print $NF}')
mkdir -p "$site/.well-known"
printf '{"version": 1, "repository_url": "%s", "signature_keys": ["%s\\n"]}\n' \
	"$url" "$(printf '%s' "$public_key" | awk '{printf "%s%s", sep, $0; sep = "\\n"}')" \
	>"$site/.well-known/duckdb-extension-repo.json"

{
	cat <<EOF
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>DuckDB extensions</title>
<style>
body { font-family: system-ui, sans-serif; max-width: 50rem; margin: 2rem auto; padding: 0 1rem; line-height: 1.5; }
pre { background: #f4f4f4; padding: 0.8rem; overflow-x: auto; }
table { border-collapse: collapse; }
th, td { text-align: left; padding: 0.2rem 1.2rem 0.2rem 0; }
</style>
</head>
<body>
<h1>DuckDB extensions</h1>
<p>An extension repository for DuckDB. Register it once:</p>
<pre>SET allow_extension_repositories = 'allowed';
CREATE EXTENSION REPOSITORY IF NOT EXISTS extras WITH PREFIX '$url';</pre>
<p>DuckDB answers with the fingerprint of the key that signs these extensions. It should be:</p>
<pre>sha256:$fingerprint</pre>
<p>Then install an extension from it, and load it in later sessions:</p>
<pre>INSTALL AND LOAD &lt;extension&gt; FROM extras;
LOAD &lt;extension&gt; FROM extras;</pre>
<p>An extension is built for one DuckDB version and one platform. These are here:</p>
<table>
<tr><th>Extension</th><th>DuckDB</th><th>Platforms</th></tr>
EOF
	(cd "$site" && find . -name '*.duckdb_extension.*' | sed 's|^\./||' | sort -V) |
		awk -F/ '{
			extension = $3; sub(/\.duckdb_extension\.(gz|wasm)$/, "", extension)
			key = extension "</td><td>" $1
			if (!(key in platforms)) order[++count] = key
			platforms[key] = platforms[key] (platforms[key] == "" ? "" : ", ") $2
		}
		END { for (i = 1; i <= count; i++) printf "<tr><td>%s</td><td>%s</td></tr>\n", order[i], platforms[order[i]] }'
	cat <<EOF
</table>
</body>
</html>
EOF
} >"$site/index.html"

echo "key fingerprint: sha256:$fingerprint"
