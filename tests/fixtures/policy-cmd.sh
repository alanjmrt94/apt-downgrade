#!/usr/bin/env bash
# APT_DOWNGRADE_POLICY_CMD helper: cat fixture for $PACKAGE
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
pkg="${PACKAGE:-}"
file="${ROOT}/policy-${pkg}.txt"
if [[ -f "$file" ]]; then
  cat "$file"
else
  printf '%s:\n  Installed: (none)\n' "$pkg"
fi
