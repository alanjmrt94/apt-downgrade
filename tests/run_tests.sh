#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${ROOT_DIR}/build/apt-downgrade"
FIXTURE="${ROOT_DIR}/tests/fixtures/apt-list-sample.txt"
PASS=0
FAIL=0
OUT="/tmp/apt-downgrade-test-out.$$"
ERR="/tmp/apt-downgrade-test-err.$$"

if [[ ! -x "$BIN" ]]; then
  echo "Error: binario no encontrado. Ejecutá 'make build' antes."
  exit 1
fi

# Invocada vía trap EXIT (shellcheck no lo ve como reachable)
# shellcheck disable=SC2317,SC2329
cleanup() {
  rm -f "$OUT" "$ERR"
}
trap cleanup EXIT

assert_exit() {
  local expected="$1"
  shift
  local actual=0
  set +e
  "$@" >"$OUT" 2>"$ERR"
  actual=$?
  set -e
  if [[ "$actual" -eq "$expected" ]]; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: esperado exit $expected, obtuvo $actual"
    echo "  cmd: $*"
    echo "  stdout:"
    cat "$OUT"
    echo "  stderr:"
    cat "$ERR"
  fi
}

assert_stdout_contains() {
  local needle="$1"
  if grep -Fq -- "$needle" "$OUT"; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: stdout no contiene: $needle"
    echo "  stdout:"
    cat "$OUT"
  fi
}

assert_stdout_not_contains() {
  local needle="$1"
  if grep -Fq -- "$needle" "$OUT"; then
    FAIL=$((FAIL + 1))
    echo "FAIL: stdout no debería contener: $needle"
    echo "  stdout:"
    cat "$OUT"
  else
    PASS=$((PASS + 1))
  fi
}

assert_stderr_contains() {
  local needle="$1"
  if grep -Fq -- "$needle" "$ERR"; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: stderr no contiene: $needle"
    echo "  stderr:"
    cat "$ERR"
  fi
}

# Inglés por defecto en tests (independiente del locale de la máquina)
export LC_ALL=C
export LANG=C
unset LANGUAGE
unset APT_DOWNGRADE_LANG
export APT_DOWNGRADE_ALLOW_HOOKS=1
export APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}"

echo "== Tests de CLI (en) =="

assert_exit 0 "$BIN" --help
assert_stdout_contains "apt-downgrade"
assert_stdout_contains "1.5.5-beta"
assert_stdout_contains "Usage:"
assert_stdout_contains "--dry-run"
assert_stdout_contains "--json"
assert_stdout_contains "Commands:"
assert_stdout_contains "phasing"
assert_stdout_contains "release"
assert_stdout_contains "Examples:"
assert_stdout_contains "man apt-downgrade"

assert_exit 0 "$BIN" -h
assert_stdout_contains "Usage:"

assert_exit 1 "$BIN"
assert_stderr_contains "apt-downgrade"
assert_stderr_contains "Usage:"
assert_stderr_contains "Examples:"

assert_exit 1 "$BIN" --current 1.0
assert_stderr_contains "Usage:"

assert_exit 1 "$BIN" --current 1.0 --unknown
assert_stderr_contains "Usage:"

echo "== Tests de parsing / dry-run (en) =="

assert_exit 0 "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run
assert_stdout_contains "Packages matching"
assert_stdout_contains "demo-tool (noble)"
assert_stdout_contains "demo-lib (noble-updates,noble-security)"
assert_stdout_contains "sudo apt install --allow-downgrades"
assert_stdout_contains "demo-tool=1.0.0-1"
assert_stdout_contains "demo-lib=1.0.0-1"
assert_stdout_contains "Dry-run mode"
assert_stdout_contains "(2)"

assert_exit 0 "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --json
assert_stdout_contains '"version":'
assert_stdout_contains '"current": "1.2.3-1"'
assert_stdout_contains '"downgrade": "1.0.0-1"'
assert_stdout_contains '"name": "demo-tool"'
assert_stdout_contains '"name": "demo-lib"'
assert_stdout_contains '"command": "apt install --allow-downgrades'
assert_stdout_contains 'demo-tool=1.0.0-1'
assert_stdout_not_contains "Packages matching"
assert_stdout_not_contains "Dry-run mode"

assert_exit 0 "$BIN" --current 0.0.0-not-installed --downgrade 0.0.0-1 --json
assert_stdout_contains '"packages": ['
assert_stdout_contains '"command": null'

assert_exit 0 "$BIN" --current 23.13.9-8ubuntu5.2 --downgrade 23.0.0 --dry-run
assert_stdout_contains "accountsservice (resolute-updates,resolute-security)"

assert_exit 0 "$BIN" --current 1:2.0.34-1ubuntu3 --downgrade 1:2.0.30-1 --dry-run
assert_stdout_contains "acpid (resolute)"

assert_exit 0 "$BIN" --current 0.0.0-not-installed --downgrade 0.0.0-1 --dry-run
assert_stdout_contains "No packages found"
assert_stdout_not_contains "Command to run"

echo "== Tests de confirmación y privilegios (en) =="

# Root se chequea antes del prompt: sin privilegios no hay apply ni pregunta.
assert_exit 1 env APT_DOWNGRADE_FORCE_NONROOT=1 APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}" \
  LC_ALL=C LANG=C "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --yes
assert_stderr_contains "requires root privileges"

set +e
printf 'n\n' | env APT_DOWNGRADE_FORCE_NONROOT=1 LC_ALL=C LANG=C \
  APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}" \
  "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 >"$OUT" 2>"$ERR"
actual=$?
set -e
if [[ "$actual" -eq 1 ]]; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: sin root esperaba exit 1, obtuvo $actual"
fi
assert_stderr_contains "requires root privileges"

if [[ "$(id -u)" -eq 0 ]]; then
  set +e
  printf 'n\n' | env LC_ALL=C LANG=C APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}" \
    "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 >"$OUT" 2>"$ERR"
  actual=$?
  set -e
  if [[ "$actual" -eq 0 ]]; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: cancelación esperaba exit 0, obtuvo $actual"
  fi
  assert_stdout_contains "Operation cancelled"

  set +e
  printf 's\n' | env LC_ALL=C LANG=C APT_DOWNGRADE_LANG=en \
    APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}" \
    "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 >"$OUT" 2>"$ERR"
  actual=$?
  set -e
  if [[ "$actual" -eq 0 ]]; then
    PASS=$((PASS + 1))
  else
    FAIL=$((FAIL + 1))
    echo "FAIL: inglés 's' no debe confirmar; exit $actual"
  fi
  assert_stdout_contains "Operation cancelled"
fi

echo "== Tests de idioma =="

assert_exit 0 env APT_DOWNGRADE_LANG=es LC_ALL=C "$BIN" --help
assert_stdout_contains "Uso:"
assert_stdout_contains "Ejemplos:"
assert_stdout_contains "Opciones más usadas"

assert_exit 0 env APT_DOWNGRADE_LANG=es LC_ALL=C APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}" \
  "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run
assert_stdout_contains "Paquetes que coinciden"
assert_stdout_contains "Modo dry-run"

assert_exit 0 env APT_DOWNGRADE_LANG=en LC_ALL=es_AR.UTF-8 "$BIN" --help
assert_stdout_contains "Usage:"

assert_exit 0 env APT_DOWNGRADE_LANG=pt_BR LC_ALL=C "$BIN" --help
assert_stdout_contains "Uso:"
assert_stdout_contains "Mais informações"
assert_stdout_contains "exigem"

assert_exit 0 env APT_DOWNGRADE_LANG=fr LC_ALL=C "$BIN" --help
assert_stdout_contains "Utilisation"
assert_stdout_contains "Exemples"

assert_exit 0 env APT_DOWNGRADE_LANG=de LC_ALL=C "$BIN" --help
assert_stdout_contains "Verwendung"
assert_stdout_contains "Beispiele"

assert_exit 0 env APT_DOWNGRADE_LANG=ja LC_ALL=C "$BIN" --help
assert_stdout_contains "使い方"

assert_exit 0 env APT_DOWNGRADE_LANG=zh_CN LC_ALL=C "$BIN" --help
assert_stdout_contains "用法"

assert_exit 0 env APT_DOWNGRADE_LANG=zh_TW LC_ALL=C "$BIN" --help
assert_stdout_contains "用法"
assert_stdout_contains "範例"

assert_exit 0 env APT_DOWNGRADE_LANG=xx LC_ALL=C "$BIN" --help
assert_stdout_contains "Usage:"

assert_exit 0 env LC_ALL=C LANG=fi_FI.UTF-8 "$BIN" --help
assert_stdout_contains "Usage:"

echo "== Tests multi-pair / map =="

assert_exit 0 "$BIN" --map 1.2.3-1=1.0.0-1 --dry-run
assert_stdout_contains "demo-tool=1.0.0-1"
assert_stdout_contains "demo-lib=1.0.0-1"

assert_exit 0 "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 \
  --current 23.13.9-8ubuntu5.2 --downgrade 23.0.0 --dry-run
assert_stdout_contains "demo-tool=1.0.0-1"
assert_stdout_contains "accountsservice=23.0.0"

echo "== Tests phasing =="

PHASE_LIST="${ROOT_DIR}/tests/fixtures/phased-list.txt"
POLICY_CMD="${ROOT_DIR}/tests/fixtures/policy-cmd.sh"
chmod +x "$POLICY_CMD"

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --dry-run
assert_stdout_contains "demo-phased"
assert_stdout_contains "2.0.0-1ubuntu2"
assert_stdout_contains "2.0.0-1ubuntu1"
assert_stdout_contains "phased 40"
assert_stdout_contains "Dry-run mode"
assert_stdout_not_contains "demo-ok="

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --json
assert_stdout_contains '"mode": "phasing"'
assert_stdout_contains '"phased_percent": 40'
assert_stdout_contains '"downgrade": "2.0.0-1ubuntu1"'

echo "== Tests release (fixtures, dry-run) =="

OSREL="${ROOT_DIR}/tests/fixtures/os-release-resolute.txt"
SRCDIR="${ROOT_DIR}/tests/fixtures/sources"
PROBE="${ROOT_DIR}/tests/fixtures/release-probe.sh"
chmod +x "$PROBE"
REL_LIST="${ROOT_DIR}/tests/fixtures/apt-list-sample.txt"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" LC_ALL=C LANG=C \
  "$BIN" release --list-targets
assert_stdout_contains "noble"
assert_stdout_contains "jammy"
assert_stdout_contains "focal"
assert_stdout_contains "from resolute"
assert_stdout_not_contains "  - resolute"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --dry-run
assert_stdout_contains "EXPERIMENTAL"
assert_stdout_contains "third-party.list"
assert_stdout_contains "demo-tool=1.0.0-1"
assert_stdout_contains "Dry-run mode"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --json
assert_stdout_contains '"mode": "release"'
assert_stdout_contains '"to": "noble"'
assert_stdout_contains '"action": "pin"'

assert_exit 1 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_FORCE_NONROOT=1 \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --apply --yes
assert_stderr_contains "i-understand-this-can-break-ubuntu"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="${ROOT_DIR}/tests/fixtures/os-release-stonking.txt" \
  LC_ALL=C LANG=C \
  "$BIN" release --list-targets
assert_stdout_contains "from stonking"
assert_stdout_contains "resolute"

PROP_LIST="${ROOT_DIR}/tests/fixtures/proposed-list.txt"
assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PROP_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" \
  APT_DOWNGRADE_OS_RELEASE="$OSREL" LC_ALL=C LANG=C \
  "$BIN" proposed --dry-run
assert_stdout_contains "demo-proposed"
assert_stdout_contains "2.0.0-1ubuntu2"
assert_stdout_contains "2.0.0-1ubuntu1"
assert_stdout_contains "Dry-run mode"
assert_stdout_not_contains "demo-ok="

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PROP_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" \
  APT_DOWNGRADE_OS_RELEASE="$OSREL" LC_ALL=C LANG=C \
  "$BIN" proposed --json
assert_stdout_contains '"mode": "proposed"'
assert_stdout_contains '"downgrade": "2.0.0-1ubuntu1"'

assert_exit 1 "$BIN" not-a-command
assert_stderr_contains "unknown command"

echo "== Tests glob / pending / essential / write-plan / restore =="

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --include 'demo-ph*' --dry-run
assert_stdout_contains "demo-phased"
assert_stdout_not_contains "demo-lib="

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --show-pending --dry-run
assert_stdout_contains "Pending phased"
assert_stdout_contains "demo-pending"

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --hold-phased --dry-run
assert_stdout_contains "apt-mark hold demo-phased"
assert_stdout_contains "apt-mark hold demo-pending"

PROBE_EMPTY="${ROOT_DIR}/tests/fixtures/release-probe-empty.sh"
chmod +x "$PROBE_EMPTY"
ESS_LIST="${ROOT_DIR}/tests/fixtures/phased-list.txt"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${ESS_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE_EMPTY" \
  APT_DOWNGRADE_SKIP_MIRROR_CHECK=1 \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --dry-run --include libc6
assert_stdout_contains "blocked essential"
assert_stdout_contains "libc6"

PLAN_OUT="${ROOT_DIR}/tmp/test-release-plan.sh"
mkdir -p "${ROOT_DIR}/tmp"
rm -f "$PLAN_OUT"
assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  APT_DOWNGRADE_SKIP_MIRROR_CHECK=1 \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --dry-run --write-plan "$PLAN_OUT"
assert_stdout_contains "Plan written"
test -f "$PLAN_OUT"
if grep -q 'apt-get install --allow-downgrades' "$PLAN_OUT"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: write-plan missing install lines"
fi

# restore-sources: create bak + temp pin, then restore
RESTORE_ROOT="${ROOT_DIR}/tmp/restore-apt"
rm -rf "$RESTORE_ROOT"
mkdir -p "$RESTORE_ROOT/sources.list.d" "$RESTORE_ROOT/preferences.d"
echo "deb https://example.com/x stable main" >"$RESTORE_ROOT/sources.list.d/extra.list.apt-downgrade.bak"
echo "#deb https://example.com/x stable main" >"$RESTORE_ROOT/sources.list.d/extra.list"
echo "pin" >"$RESTORE_ROOT/preferences.d/apt-downgrade-noble"
echo "deb http://archive.ubuntu.com/ubuntu noble main" \
  >"$RESTORE_ROOT/sources.list.d/apt-downgrade-noble.list"
assert_exit 0 env APT_DOWNGRADE_SOURCES_DIR="$RESTORE_ROOT" LC_ALL=C LANG=C \
  "$BIN" release --restore-sources --yes --i-understand-this-can-break-ubuntu
assert_stdout_contains "Restored sources"
test -f "$RESTORE_ROOT/sources.list.d/extra.list"
test ! -f "$RESTORE_ROOT/preferences.d/apt-downgrade-noble"
test ! -f "$RESTORE_ROOT/sources.list.d/apt-downgrade-noble.list"
if grep -q 'example.com' "$RESTORE_ROOT/sources.list.d/extra.list"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: restore did not restore bak content"
fi

# restore os-release: keep Ubuntu-style symlink, restore destination content
OSREL_DIR="${ROOT_DIR}/tmp/restore-osrel"
rm -rf "$OSREL_DIR"
mkdir -p "$OSREL_DIR"
echo "VERSION_CODENAME=resolute" >"$OSREL_DIR/usr-lib-os-release"
ln -s usr-lib-os-release "$OSREL_DIR/os-release"
echo "VERSION_CODENAME=noble" >"$OSREL_DIR/usr-lib-os-release"
echo "VERSION_CODENAME=resolute" >"$OSREL_DIR/os-release.apt-downgrade.bak"
assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL_DIR/os-release" \
  APT_DOWNGRADE_SOURCES_DIR="$RESTORE_ROOT" LC_ALL=C LANG=C \
  "$BIN" release --restore-sources --yes --i-understand-this-can-break-ubuntu
if test -L "$OSREL_DIR/os-release"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: restore broke os-release symlink"
fi
if grep -q 'VERSION_CODENAME=resolute' "$OSREL_DIR/usr-lib-os-release"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: restore did not restore os-release target content"
fi
if test ! -f "$OSREL_DIR/os-release.apt-downgrade.bak"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: os-release bak leftover after restore"
fi

echo "== Tests P2 (parser, flags, origins, timeout) =="

LONG_VER="1."
for _ in $(seq 1 300); do
  LONG_VER="${LONG_VER}0"
done
assert_exit 1 "$BIN" --current "$LONG_VER" --downgrade 1.0.0-1 --dry-run
assert_stderr_contains "invalid version token"

assert_exit 1 "$BIN" --current 1.2.3-1 --current 9.9.9-1 --downgrade 1.0.0-1 --dry-run
assert_stderr_contains "Usage:"

assert_exit 1 env APT_DOWNGRADE_LIST_CMD=false LC_ALL=C LANG=C \
  "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run
assert_stderr_contains "could not get the list"

HOOK_PWN="${ROOT_DIR}/tmp/hook-pwned"
rm -f "$HOOK_PWN"
assert_exit 1 env APT_DOWNGRADE_LIST_CMD="cat ${FIXTURE}; touch ${HOOK_PWN}" \
  LC_ALL=C LANG=C \
  "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run
assert_stderr_contains "could not get the list"
if test ! -f "$HOOK_PWN"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: hook con ; ejecutó un segundo comando"
fi

META_LIST="${ROOT_DIR}/tests/fixtures/apt-list-metachar.txt"
assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${META_LIST}" LC_ALL=C LANG=C \
  "$BIN" --current 1.2.3-1 --downgrade 1.0.0-1 --dry-run
assert_stdout_contains "demo-tool=1.0.0-1"
assert_stdout_not_contains "evil;pkg"
assert_stdout_not_contains "bad name"

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" LC_ALL=C LANG=C \
  "$BIN" phasing --json
assert_stdout_contains '"command": "apt install --allow-downgrades'

assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PROP_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" \
  APT_DOWNGRADE_OS_RELEASE="$OSREL" LC_ALL=C LANG=C \
  "$BIN" proposed --dry-run
assert_stdout_contains "apt install --allow-downgrades"

NOTNOBLE_LIST="${ROOT_DIR}/tests/fixtures/proposed-not-noble-list.txt"
assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${NOTNOBLE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" \
  APT_DOWNGRADE_OS_RELEASE="$OSREL" LC_ALL=C LANG=C \
  "$BIN" proposed --json
assert_stdout_not_contains "demo-notnoble"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  APT_DOWNGRADE_SKIP_MIRROR_CHECK=1 \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --apply --dry-run --i-understand-this-can-break-ubuntu
assert_stdout_contains "Dry-run mode"

assert_exit 0 env APT_DOWNGRADE_OS_RELEASE="$OSREL" \
  APT_DOWNGRADE_SOURCES_DIR="$SRCDIR" \
  APT_DOWNGRADE_LIST_CMD="cat ${REL_LIST}" \
  APT_DOWNGRADE_RELEASE_PROBE_CMD="$PROBE" \
  APT_DOWNGRADE_SKIP_MIRROR_CHECK=1 \
  LC_ALL=C LANG=C \
  "$BIN" release --to noble --dry-run --apply --i-understand-this-can-break-ubuntu
assert_stdout_contains "Dry-run mode"

PWN_MARK="${ROOT_DIR}/tmp/timeout-pwned"
rm -f "$PWN_MARK"
assert_exit 0 env APT_DOWNGRADE_LIST_CMD="cat ${PHASE_LIST}" \
  APT_DOWNGRADE_POLICY_CMD="${POLICY_CMD}" \
  APT_DOWNGRADE_CMD_TIMEOUT="8;touch ${PWN_MARK}" \
  LC_ALL=C LANG=C \
  "$BIN" phasing --dry-run
if test ! -f "$PWN_MARK"; then
  PASS=$((PASS + 1))
else
  FAIL=$((FAIL + 1))
  echo "FAIL: CMD_TIMEOUT no numérico se interpoló"
fi

# restore de symlink os-release ya cubierto arriba; madison de suite destino
# queda en el probe fixture (no usa madison de la serie actual).

echo "== Tests hooks de ruta (ALLOW_HOOKS) =="

FAKE_OS="${ROOT_DIR}/tmp/os-release-fake"
mkdir -p "${ROOT_DIR}/tmp"
printf 'VERSION_CODENAME=testdistro\n' >"$FAKE_OS"
assert_exit 1 env APT_DOWNGRADE_OS_RELEASE="$FAKE_OS" LC_ALL=C LANG=C \
  "$BIN" release --list-targets
assert_stderr_contains "unknown Ubuntu codename"

assert_exit 0 env -u APT_DOWNGRADE_ALLOW_HOOKS \
  APT_DOWNGRADE_OS_RELEASE="$FAKE_OS" LC_ALL=C LANG=C \
  "$BIN" release --list-targets
assert_stdout_not_contains "testdistro"

assert_exit 1 env -u APT_DOWNGRADE_ALLOW_HOOKS \
  APT_DOWNGRADE_FORCE_NONROOT=1 \
  APT_DOWNGRADE_SOURCES_DIR="$RESTORE_ROOT" LC_ALL=C LANG=C \
  "$BIN" release --restore-sources --yes --i-understand-this-can-break-ubuntu
assert_stderr_contains "requires root privileges"

echo "== Tests sanitización (trackeados) =="
assert_exit 0 "${ROOT_DIR}/scripts/ci-check-sanitized-docs.sh"
assert_stdout_contains "Sanitized-docs OK"

echo
echo "Resultado: ${PASS} ok, ${FAIL} fallos"
if [[ "$FAIL" -ne 0 ]]; then
  exit 1
fi
exit 0
