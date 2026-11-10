#!/usr/bin/env bash
# Run Scampi's opt-in live integration suites.
#
# Secrets are read from the environment or from a private env file. They are
# never printed. RDP remains a manual smoke checklist because it opens a window.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
DEFAULT_ENV_FILE="$ROOT_DIR/scripts/live-test.env"
cd "$ROOT_DIR"

MODE="auto"
ENV_FILE=""
DRY_RUN=0
CHECK_RDP=0
RAN=0

usage() {
    cat <<'EOF'
Usage: scripts/live-tests.sh [options]

Options:
  --ssh                 run the live SSH/SFTP test
  --bitwarden           run the read-only Bitwarden/Vaultwarden test
  --all                 run both live suites
  --env-file FILE       load variables from FILE before checking them
  --rdp-check           print external RDP binaries and the manual checklist
  --dry-run             validate configuration and print commands only
  -h, --help            show this help

Without --env-file, SCAMPI_LIVE_ENV or scripts/live-test.env is loaded.
With no mode option, configured suites are detected from the environment:
  SCAMPI_TEST_SSH_HOST/USER + SCAMPI_TEST_SSH_PASSWORD or _KEY
  SCAMPI_TEST_BW_SESSION

Required SSH variables:
  SCAMPI_TEST_SSH_HOST, SCAMPI_TEST_SSH_USER
  SCAMPI_TEST_SSH_PASSWORD or SCAMPI_TEST_SSH_KEY
Optional:
  SCAMPI_TEST_SSH_PORT (default 22), SCAMPI_TEST_SSH_PASSPHRASE

Required Bitwarden variable:
  SCAMPI_TEST_BW_SESSION

Examples:
  scripts/live-tests.sh --ssh
  scripts/live-tests.sh --env-file "$HOME/.config/scampi-live.env" --all
  scripts/live-tests.sh --rdp-check
EOF
}

while (($# > 0)); do
    case "$1" in
        --ssh) MODE="ssh" ;;
        --bitwarden) MODE="bitwarden" ;;
        --all) MODE="all" ;;
        --env-file)
            [[ $# -ge 2 ]] || { echo "missing value for --env-file" >&2; exit 2; }
            ENV_FILE="$2"
            shift
            ;;
        --rdp-check) CHECK_RDP=1 ;;
        --dry-run) DRY_RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

if [[ -z "$ENV_FILE" && -n "${SCAMPI_LIVE_ENV:-}" ]]; then
    ENV_FILE="$SCAMPI_LIVE_ENV"
fi
if [[ -z "$ENV_FILE" && -f "$DEFAULT_ENV_FILE" ]]; then
    ENV_FILE="$DEFAULT_ENV_FILE"
fi
if [[ -n "$ENV_FILE" ]]; then
    if [[ ! -f "$ENV_FILE" ]]; then
        echo "env file not found: $ENV_FILE" >&2
        exit 2
    fi
    perms=""
    if command -v stat >/dev/null 2>&1; then
        perms="$(stat -c '%a' "$ENV_FILE" 2>/dev/null || stat -f '%Lp' "$ENV_FILE" 2>/dev/null || true)"
    fi
    set -a
    # shellcheck disable=SC1090
    source "$ENV_FILE"
    set +a
    if [[ -n "$perms" ]] && (( (8#$perms & 8#077) != 0 )); then
        if [[ -n "${SCAMPI_TEST_SSH_PASSWORD:-}${SCAMPI_TEST_SSH_PASSPHRASE:-}${SCAMPI_TEST_BW_SESSION:-}" ]]; then
            echo "warning: $ENV_FILE contains secrets and is readable by group/others; use chmod 600" >&2
        fi
    fi
fi

require_vars() {
    local missing=0
    local name
    for name in "$@"; do
        if [[ -z "${!name:-}" ]]; then
            echo "missing required variable: $name" >&2
            missing=1
        fi
    done
    return "$missing"
}

require_ssh() {
    require_vars SCAMPI_TEST_SSH_HOST SCAMPI_TEST_SSH_USER || return 1
    if [[ -z "${SCAMPI_TEST_SSH_PASSWORD:-}" && -z "${SCAMPI_TEST_SSH_KEY:-}" ]]; then
        echo "missing SCAMPI_TEST_SSH_PASSWORD or SCAMPI_TEST_SSH_KEY" >&2
        return 1
    fi
    if [[ -n "${SCAMPI_TEST_SSH_PASSWORD:-}" && -n "${SCAMPI_TEST_SSH_KEY:-}" ]]; then
        echo "warning: both SSH password and key are set; key authentication wins" >&2
    fi
    if [[ -n "${SCAMPI_TEST_SSH_KEY:-}" && ! -f "${SCAMPI_TEST_SSH_KEY}" ]]; then
        echo "SSH key file not found: $SCAMPI_TEST_SSH_KEY" >&2
        return 1
    fi
}

require_bitwarden() {
    require_vars SCAMPI_TEST_BW_SESSION || return 1
    if ! command -v bw >/dev/null 2>&1; then
        echo "bw CLI not found on PATH" >&2
        return 1
    fi
}

run_cargo() {
    if ! command -v cargo >/dev/null 2>&1; then
        echo "cargo not found on PATH" >&2
        exit 2
    fi
    if ((DRY_RUN)); then
        printf 'would run: cargo'
        printf ' %q' "$@"
        printf '\n'
        return 0
    fi
    cargo "$@"
}

run_ssh() {
    require_ssh || exit 2
    echo "== live SSH/SFTP =="
    run_cargo test -p scampi-ssh --test live -- --ignored --nocapture
    RAN=1
}

run_bitwarden() {
    require_bitwarden || exit 2
    echo "== read-only Bitwarden/Vaultwarden =="
    run_cargo test -p scampi-bitwarden --test live -- --ignored --nocapture
    RAN=1
}

run_rdp_check() {
    echo "== RDP backend check =="
    local found=0
    local binary
    for binary in xfreerdp wfreerdp mstsc; do
        if command -v "$binary" >/dev/null 2>&1; then
            echo "found: $binary ($(command -v "$binary"))"
            found=1
        fi
    done
    if ((found == 0)); then
        echo "no RDP backend found on PATH"
    fi
    echo "RDP is a GUI process; follow the manual checklist in:"
    echo "  docs/en/integration-testing.md#live-rdp-smoke-test"
    echo "  docs/it/test-integrazione.md#smoke-test-rdp-live"
}

ssh_configured() {
    [[ -n "${SCAMPI_TEST_SSH_HOST:-}" && -n "${SCAMPI_TEST_SSH_USER:-}" ]] || return 1
    [[ -n "${SCAMPI_TEST_SSH_PASSWORD:-}" || -n "${SCAMPI_TEST_SSH_KEY:-}" ]]
}

case "$MODE" in
    ssh) run_ssh ;;
    bitwarden) run_bitwarden ;;
    all) run_ssh; run_bitwarden ;;
    auto)
        if ssh_configured; then
            run_ssh
        fi
        if [[ -n "${SCAMPI_TEST_BW_SESSION:-}" ]]; then
            run_bitwarden
        fi
        if ((RAN == 0 && CHECK_RDP == 0)); then
            echo "no live suite configured; set SSH or Bitwarden variables or pass --ssh/--bitwarden" >&2
            usage >&2
            exit 2
        fi
        ;;
esac

if ((CHECK_RDP)); then
    run_rdp_check
fi

if ((RAN)); then
    echo "Live suites completed. Record the endpoint versions in the Phase G checklist."
fi
