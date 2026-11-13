#!/usr/bin/env bash
# Fetch the parts of the IHP Open PDK that the sg13g2 converter reads and
# convert them for VACASK.
#
# Usage: ci/install-ihp-pdk.sh [--openvaf-dir DIR] [pdk_root]
#   pdk_root       new directory for the PDK (default: ./ihp-pdk)
#   --openvaf-dir  directory containing openvaf-r (default: ./openvaf-cache)
#
# Afterwards set PDK_ROOT to pdk_root and PDK to ihp-sg13g2 to run the tests
# labelled requires_ihp_pdk.
set -euo pipefail

# Pinned commit on the dev branch. Rerun the IHP tests when you bump it.
IHP_PDK_REPO="https://github.com/IHP-GmbH/IHP-Open-PDK.git"
IHP_PDK_COMMIT="cc9afba57e0ec1b5ba77e6bbb638ba9dbe5866b8"

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SOURCE_DIR="$(dirname "$SCRIPT_DIR")"
OPENVAF_DIR="$SOURCE_DIR/openvaf-cache"
PDK_DIR="$SOURCE_DIR/ihp-pdk"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --openvaf-dir) OPENVAF_DIR="$2"; shift 2 ;;
    -*) echo "Unknown option: $1" >&2; exit 1 ;;
    *) PDK_DIR="$1"; shift ;;
  esac
done
OPENVAF_DIR="$(cd "$OPENVAF_DIR" && pwd)"
PDK_DIR="$(mkdir -p "$PDK_DIR" && cd "$PDK_DIR" && pwd)"
PDK_NAME=ihp-sg13g2
MARKER=.vacask-ci-pdk

# The checkout below throws away local changes, so never run it on a PDK
# someone else installed
if [ -n "$(ls -A "$PDK_DIR")" ] && [ ! -f "$PDK_DIR/$MARKER" ]; then
  echo "Error: $PDK_DIR is not empty and was not made by this script" >&2
  exit 1
fi

echo "==> Fetching IHP PDK $IHP_PDK_COMMIT"
cd "$PDK_DIR"
if [ ! -d .git ]; then
  git init -q
  git remote add origin "$IHP_PDK_REPO"
  touch "$MARKER"
fi
# Only what the converter reads or patches. That is a few MB, the whole
# repository with its submodules is far larger.
git sparse-checkout set \
  "$PDK_NAME/libs.tech/ngspice" \
  "$PDK_NAME/libs.tech/verilog-a" \
  "$PDK_NAME/libs.tech/xschem" \
  "$PDK_NAME/libs.ref/sg13g2_stdcell/spice" \
  "$PDK_NAME/libs.ref/sg13g2_stdcell/sym" \
  "$PDK_NAME/libs.ref/sg13g2_io/spice"
git fetch -q --depth 1 --filter=blob:none origin "$IHP_PDK_COMMIT"
git checkout -q --force FETCH_HEAD

echo "==> Converting IHP PDK"
PDK_ROOT="$PDK_DIR" PDK="$PDK_NAME" OPENVAF_DIR="$OPENVAF_DIR" \
  PYTHONPATH="$SOURCE_DIR/python/src${PYTHONPATH:+:$PYTHONPATH}" \
  python3 -m vacask.sg13g2tovc

# The converter only warns about files it cannot find, so check that the
# models the tests include are there
if [ ! -f "$PDK_DIR/$PDK_NAME/libs.tech/vacask/models/sg13g2_vacask_common.lib" ]; then
  echo "Error: conversion did not produce sg13g2_vacask_common.lib" >&2
  exit 1
fi

echo "==> IHP PDK ready in $PDK_DIR"
