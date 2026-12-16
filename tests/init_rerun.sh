#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
tmp="$(mktemp -d "${TMPDIR:-/tmp}/init-test.XXXXXX")"
trap 'rm -r "$tmp"' EXIT
cp init.sh CMakeLists.txt install.sh "$tmp/"
cd "$tmp"
git init -q
git remote add origin https://github.com/example/notes.git
sh init.sh --yes --name Notes --repo "" --bundle-id com.custom.notes
sh init.sh --yes --author "New Author"
grep -Fq 'set(APP_GITHUB_REPO "" ' CMakeLists.txt
grep -Fq 'set(APP_BUNDLE_ID "com.custom.notes" ' CMakeLists.txt
grep -Fq 'REPO="${REPO:-}"' install.sh
sh init.sh --yes --repo example/new-notes
grep -Fq 'set(APP_GITHUB_REPO "example/new-notes" ' CMakeLists.txt
grep -Fq 'set(APP_BUNDLE_ID "com.custom.notes" ' CMakeLists.txt
