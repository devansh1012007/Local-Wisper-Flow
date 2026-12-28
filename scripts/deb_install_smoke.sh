#!/usr/bin/env bash
# Deterministic .deb install, upgrade, and remove smoke test (Issue #90).
#
# Usage:
#   scripts/deb_install_smoke.sh --deb <path/to/local-wisper-flow_*.deb>
#   scripts/deb_install_smoke.sh --deb <v1.deb> --upgrade-deb <v2.deb>
#
# Verifies:
#   1. Package metadata and required payload layout via dpkg-deb.
#   2. Clean install via dpkg -i (resolving Depends via apt-get if needed).
#   3. Zero missing shared libraries via ldd on the packaged binary.
#   4. `local-wisper-flow --smoke` exits 0 with the expected banner.
#   5. `local-wisper-flow doctor` exits 0 or 1 (honest headless/no-model contract)
#      with its expected header (fails on crash / missing lib / usage errors).
#   6. Seeded user data under LWF_HOME survives package upgrade intact.
#   7. Package removal (`dpkg -r`) deletes package-owned files while retaining
#      all user data under LWF_HOME byte-for-byte.

set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

PKG_NAME="local-wisper-flow"
BIN_WRAPPER="/usr/bin/local-wisper-flow"
BIN_REAL="/usr/lib/local-wisper-flow/local-wisper-flow"
UNIT_FILE="/usr/lib/systemd/user/localwisperflow.service"
DESKTOP_FILE="/usr/share/applications/local-wisper-flow.desktop"
ICON_FILE="/usr/share/icons/hicolor/48x48/apps/local-wisper-flow.png"

DEB_PATH=""
UPGRADE_DEB_PATH=""

usage() {
  cat <<'EOF'
Usage: scripts/deb_install_smoke.sh --deb <path.deb> [--upgrade-deb <newer.deb>]
EOF
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --deb)
      [ "$#" -ge 2 ] || { echo "::error::--deb requires a path" >&2; exit 2; }
      DEB_PATH="$2"
      shift 2
      ;;
    --upgrade-deb)
      [ "$#" -ge 2 ] || { echo "::error::--upgrade-deb requires a path" >&2; exit 2; }
      UPGRADE_DEB_PATH="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      if [ -z "$DEB_PATH" ]; then
        DEB_PATH="$1"
        shift
      else
        echo "::error::unexpected argument: $1" >&2
        usage >&2
        exit 2
      fi
      ;;
  esac
done

if [ -z "$DEB_PATH" ]; then
  echo "::error::missing --deb <path.deb>" >&2
  usage >&2
  exit 2
fi

if [ ! -f "$DEB_PATH" ]; then
  echo "::error::.deb file not found: $DEB_PATH" >&2
  exit 1
fi

UPGRADE_MODE="upgrade"
if [ -z "$UPGRADE_DEB_PATH" ]; then
  UPGRADE_DEB_PATH="$DEB_PATH"
  UPGRADE_MODE="reinstall"
  echo "note: --upgrade-deb omitted; step 3 will run a reinstall (no --upgrade-deb provided)"
elif [ ! -f "$UPGRADE_DEB_PATH" ]; then
  echo "::error::upgrade .deb file not found: $UPGRADE_DEB_PATH" >&2
  exit 1
fi

if [ "$(id -u)" -eq 0 ]; then
  SUDO=()
else
  SUDO=(sudo)
fi

TMP_HOME="$(mktemp -d "${TMPDIR:-/tmp}/lwf-deb-smoke.XXXXXX")"
INSTALLED_BY_US=0

cleanup() {
  local rc=$?
  if [ "$INSTALLED_BY_US" -eq 1 ]; then
    # Best-effort rollback so a failed smoke run does not leave the host dirty.
    "${SUDO[@]}" dpkg -r "$PKG_NAME" >/dev/null 2>&1 || true
  fi
  rm -rf "$TMP_HOME"
  exit "$rc"
}
trap cleanup EXIT

verify_payload() {
  local deb="$1"
  echo "--- Inspecting package metadata: $deb ---"
  dpkg-deb -I "$deb"

  echo "--- Verifying required payload entries: $deb ---"
  local contents
  contents="$(dpkg-deb -c "$deb")"
  local required_paths=(
    "./usr/bin/local-wisper-flow"
    "./usr/lib/local-wisper-flow/local-wisper-flow"
    "./usr/lib/local-wisper-flow/config.json"
    "./usr/lib/local-wisper-flow/models.json"
    "./usr/lib/systemd/user/localwisperflow.service"
    "./usr/share/applications/local-wisper-flow.desktop"
    "./usr/share/icons/hicolor/48x48/apps/local-wisper-flow.png"
  )
  for rel in "${required_paths[@]}"; do
    local escaped_rel="${rel//./\\.}"
    if ! printf '%s\n' "$contents" | grep -qE "[[:space:]]${escaped_rel}$"; then
      echo "::error::missing required payload entry in $deb: $rel" >&2
      exit 1
    fi
  done
  echo "payload layout: OK"
}

install_deb() {
  local deb="$1"
  echo "--- Installing $deb ---"
  INSTALLED_BY_US=1
  if ! "${SUDO[@]}" dpkg -i "$deb"; then
    echo "dpkg -i reported missing dependencies; resolving via apt-get -f install"
    "${SUDO[@]}" apt-get update -qq
    "${SUDO[@]}" apt-get install -f -y --no-install-recommends
  fi
  local status
  status="$(dpkg-query -W -f='${Status}\n' "$PKG_NAME" 2>/dev/null || true)"
  if [ "$status" != "install ok installed" ]; then
    echo "::error::expected package status 'install ok installed', got '$status'" >&2
    exit 1
  fi
  echo "install status: $status"
}

check_runtime() {
  local phase="$1"
  echo "--- Runtime check ($phase): ldd ---"
  local ldd_out
  ldd_out="$(ldd "$BIN_REAL")"
  echo "$ldd_out"
  if printf '%s\n' "$ldd_out" | grep -q "not found"; then
    echo "::error::missing shared library detected by ldd during $phase" >&2
    exit 1
  fi

  echo "--- Runtime check ($phase): --smoke ---"
  local smoke_out
  smoke_out="$(LWF_HOME="$TMP_HOME" "$BIN_WRAPPER" --smoke)"
  echo "$smoke_out"
  case "$smoke_out" in
    *"Local WisperFlow core build:"*) echo "smoke ($phase): OK" ;;
    *)
      echo "::error::smoke banner missing during $phase" >&2
      exit 1
      ;;
  esac

  echo "--- Runtime check ($phase): doctor ---"
  local doctor_out=""
  local doctor_rc=0
  set +e
  doctor_out="$(LWF_HOME="$TMP_HOME" "$BIN_WRAPPER" doctor 2>&1)"
  doctor_rc=$?
  set -e
  echo "$doctor_out"
  # DoctorMain() returns 0 when all required checks pass, 1 when required
  # checks fail (expected on headless CI with no display, mic, or model).
  # Any other exit code (crash, missing lib, CLI error) fails the gate.
  if [ "$doctor_rc" -ne 0 ] && [ "$doctor_rc" -ne 1 ]; then
    echo "::error::doctor exited unexpectedly with code $doctor_rc during $phase" >&2
    exit 1
  fi
  case "$doctor_out" in
    *"Local WisperFlow doctor"*) echo "doctor ($phase): OK (exit $doctor_rc)" ;;
    *)
      echo "::error::doctor header missing during $phase" >&2
      exit 1
      ;;
  esac
}

verify_data_intact() {
  local phase="$1"
  local manifest="$TMP_HOME/.smoke-checksums.sha256"
  echo "--- Verifying LWF_HOME user data retained ($phase) ---"
  (cd "$TMP_HOME" && sha256sum -c "$manifest")
  echo "user data retention ($phase): OK"
}

verify_payload "$DEB_PATH"
if [ "$UPGRADE_MODE" = "upgrade" ]; then
  verify_payload "$UPGRADE_DEB_PATH"
fi

# 1. Clean install + runtime checks
install_deb "$DEB_PATH"
check_runtime "install"

# 2. Seed user data in LWF_HOME
echo "--- Seeding user data in $TMP_HOME ---"
cat > "$TMP_HOME/config.json" <<'EOF'
{
  "hotkey_code": 65508,
  "whisper_model_path": "models/ggml-base.en.bin",
  "vad_threshold": 0.5,
  "smoke_sentinel": "issue-90-retain-me"
}
EOF
cat > "$TMP_HOME/dictionary.json" <<'EOF'
{
  "terms": ["LocalWisperFlow", "Issue90Sentinel"]
}
EOF
printf '{"ts":"2026-12-28T00:00:00Z","text":"issue-90 smoke retention"}\n' > "$TMP_HOME/history.jsonl"
(
  cd "$TMP_HOME"
  sha256sum config.json dictionary.json history.jsonl > .smoke-checksums.sha256
)

# 3. Upgrade or reinstall + verify runtime + user data retention
if [ "$UPGRADE_MODE" = "reinstall" ]; then
  echo "--- Step 3: reinstall (no --upgrade-deb provided) ---"
else
  echo "--- Step 3: upgrade ($DEB_PATH -> $UPGRADE_DEB_PATH) ---"
fi
install_deb "$UPGRADE_DEB_PATH"
check_runtime "$UPGRADE_MODE"
verify_data_intact "after $UPGRADE_MODE"

# 4. Remove + verify package files removed + user data still retained
echo "--- Removing $PKG_NAME ---"
"${SUDO[@]}" dpkg -r "$PKG_NAME"
INSTALLED_BY_US=0

post_status="$(dpkg-query -W -f='${Status}\n' "$PKG_NAME" 2>/dev/null || true)"
if [ "$post_status" = "install ok installed" ]; then
  echo "::error::package still reports 'install ok installed' after dpkg -r" >&2
  exit 1
fi

for path in "$BIN_WRAPPER" "$BIN_REAL" "$UNIT_FILE" "$DESKTOP_FILE" "$ICON_FILE"; do
  if [ -e "$path" ] || [ -L "$path" ]; then
    echo "::error::installed file remained after dpkg -r: $path" >&2
    exit 1
  fi
done
echo "clean removal of installed files: OK"

verify_data_intact "after remove"
echo "deb install/$UPGRADE_MODE/remove smoke test: PASSED"
