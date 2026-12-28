#!/usr/bin/env bash
# Fixture probe for release mode: PACKAGE + TARGET_SUITE via env.
set -euo pipefail
case "${PACKAGE:-}" in
  demo-tool)
    echo " demo-tool | 1.0.0-1 | ${TARGET_SUITE}/universe"
    ;;
  demo-lib)
    echo " demo-lib | 1.0.0-1 | ${TARGET_SUITE}/main"
    ;;
  *)
    # missing in target
    exit 0
    ;;
esac
