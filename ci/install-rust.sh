#!/usr/bin/env bash
# Make a Rust toolchain (>= 1.85) available on PATH.
#
# Source this file, do not run it: rustup installs into $HOME/.cargo and adds it
# to PATH only for the current shell, so a build script that runs in a later
# process needs this done again.
#
# Usage: . ci/install-rust.sh
set -euo pipefail

export PATH="$HOME/.cargo/bin:$PATH"

NEED_RUST=false
if ! command -v cargo &>/dev/null || ! command -v rustc &>/dev/null; then
  NEED_RUST=true
else
  # rustup shims without a default toolchain make rustc fail, which counts as too old
  RUST_VERSION="$(rustc --version | awk '{print $2}')" || true
  # A string compare puts 1.100 before 1.85
  if ! printf '%s\n' 1.85.0 "$RUST_VERSION" | sort -V -C; then
    echo "==> Rust $RUST_VERSION is too old, upgrading..."
    NEED_RUST=true
  fi
fi

if [ "$NEED_RUST" = true ]; then
  echo "==> Installing Rust"
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
  # shellcheck source=/dev/null
  if [ -f "$HOME/.cargo/env" ]; then
    source "$HOME/.cargo/env"
  fi
fi
