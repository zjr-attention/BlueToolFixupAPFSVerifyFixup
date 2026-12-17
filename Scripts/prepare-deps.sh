#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
mkdir -p Dependencies

# Pin both dependencies to known commits for reproducible builds.
# Lilu 1.7.3 is present in the upstream changelog at this exact commit.
# The upstream repository does not publish a Git ref named "1.7.3";
# `git clone --branch 1.7.3` therefore fails. Pin the source commit instead
# of relying on a moving branch or a guessed tag name.
LILU_URL=${LILU_URL:-https://github.com/acidanthera/Lilu.git}
LILU_COMMIT=${LILU_COMMIT:-05001c3997eb2d7f342ebf006068702732710e37}
SDK_URL=${MAC_KERNEL_SDK_URL:-https://github.com/acidanthera/MacKernelSDK.git}
SDK_COMMIT=${MAC_KERNEL_SDK_COMMIT:-3f750085caa17ec3a7880f11c11bf4f48cd6a164}

checkout_ref() {
  repo_dir=$1
  repo_url=$2
  repo_ref=$3
  label=$4

  if [ ! -d "$repo_dir/.git" ]; then
    rm -rf "$repo_dir"
    mkdir -p "$repo_dir"
    git -C "$repo_dir" init -q
    git -C "$repo_dir" remote add origin "$repo_url"
  else
    git -C "$repo_dir" remote set-url origin "$repo_url"
  fi

  if ! git -C "$repo_dir" fetch --depth 1 origin "$repo_ref"; then
    echo "Failed to fetch $label ref '$repo_ref' from $repo_url" >&2
    exit 1
  fi
  git -C "$repo_dir" checkout -q --detach FETCH_HEAD
}

if [ ! -f Dependencies/Lilu/Lilu/Headers/plugin_start.hpp ] || \
   [ "$(git -C Dependencies/Lilu rev-parse HEAD 2>/dev/null || true)" != "$LILU_COMMIT" ]; then
  checkout_ref Dependencies/Lilu "$LILU_URL" "$LILU_COMMIT" "Lilu 1.7.3"
fi

if [ ! -f Dependencies/MacKernelSDK/Library/x86_64/libkmod.a ] || \
   [ "$(git -C Dependencies/MacKernelSDK rev-parse HEAD 2>/dev/null || true)" != "$SDK_COMMIT" ]; then
  checkout_ref Dependencies/MacKernelSDK "$SDK_URL" "$SDK_COMMIT" "MacKernelSDK"
fi

[ -f Dependencies/Lilu/Lilu/Headers/plugin_start.hpp ] || {
  echo "Lilu headers were not checked out" >&2; exit 1;
}
[ -f Dependencies/Lilu/Lilu/Library/plugin_start.cpp ] || {
  echo "Lilu plugin_start.cpp was not checked out" >&2; exit 1;
}
[ -f Dependencies/MacKernelSDK/Library/x86_64/libkmod.a ] || {
  echo "MacKernelSDK libkmod.a was not checked out" >&2; exit 1;
}

printf 'Dependencies ready.\nLilu commit: %s\nMacKernelSDK commit: %s\n' \
  "$(git -C Dependencies/Lilu rev-parse HEAD)" \
  "$(git -C Dependencies/MacKernelSDK rev-parse HEAD)"
