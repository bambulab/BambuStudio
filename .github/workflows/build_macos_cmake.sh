#!/usr/bin/env bash
set -euo pipefail

cd "$RUNNER_TEMP"
archive=cmake-3.31.0-macos-universal.tar.gz
curl --fail --location --silent --show-error --retry 3 --output "$archive" \
    "https://github.com/Kitware/CMake/releases/download/v3.31.0/$archive"
echo "50d5b9f370e71c8eee87c123b7fb9272caf2bf2b372ea7c9423f10f1cd52813b  $archive" | shasum -a 256 -c -
tar -xzf "$archive"
cmake_bin="$RUNNER_TEMP/${archive%.tar.gz}/CMake.app/Contents/bin"
"$cmake_bin/cmake" --version
echo "$cmake_bin" >> "$GITHUB_PATH"
