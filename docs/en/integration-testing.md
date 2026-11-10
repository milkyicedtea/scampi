# Integration testing

Scampi has three testing layers:

1. deterministic Rust and Qt tests, run on every build
2. fake SSH/SFTP/tunnel tests, also deterministic
3. opt-in live tests against real SSH, Bitwarden, Vaultwarden, and RDP systems

Live tests are ignored by default because they need infrastructure and
credentials. They must never run in CI without dedicated test accounts.

## Deterministic suite

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace --all-targets
cmake --build build-release -j"$(nproc)"
ctest --test-dir build-release --output-on-failure
```

The Qt suite uses `QT_QPA_PLATFORM=offscreen`; it does not open a window.

The fake SSH server covers password auth, disconnect, unknown and changed host
keys, SFTP path filtering, tunnel forwarding, byte counters, and cleanup.


## Runner scripts

Use the native runner instead of remembering the cargo flags. Both runners load
`scripts/live-test.env` automatically when it exists, unless `SCAMPI_LIVE_ENV` or
an explicit env-file option is provided.

Keep the tracked template empty. Copy it outside the repository for real
credentials:

```bash
cp scripts/live-test.env ~/.config/scampi-live.env
chmod 600 ~/.config/scampi-live.env
SCAMPI_LIVE_ENV="$HOME/.config/scampi-live.env" scripts/live-tests.sh --all
```

Linux/macOS:

```bash
scripts/live-tests.sh --ssh
scripts/live-tests.sh --bitwarden
scripts/live-tests.sh --env-file "$HOME/.config/scampi-live.env" --all
scripts/live-tests.sh --rdp-check
scripts/live-tests.sh --ssh --dry-run
```

Windows PowerShell:

```powershell
.\scripts\live-tests.ps1 -Ssh
.\scripts\live-tests.ps1 -Bitwarden
.\scripts\live-tests.ps1 -EnvFile "$env:USERPROFILE\.config\scampi-live.env" -All
.\scripts\live-tests.ps1 -RdpCheck
.\scripts\live-tests.ps1 -Ssh -DryRun
```

With no suite flag, both scripts run whichever suites are configured in the
environment loaded from the template or private env file. `--dry-run`/`-DryRun` validates variables and prints the cargo
command without running it. `--rdp-check`/`-RdpCheck` lists available RDP
backends and points to the manual checklist.

Keep the env file private (`chmod 600` on Unix) and never commit it. The scripts
never print secrets. They exit with status 2 when a requested suite is missing
its required variables or tools.

## Live SSH/SFTP test

Prepare a dedicated test account and host. Do not use production credentials.
Scampi writes host keys only to a temporary file during this test.

```bash
SCAMPI_TEST_SSH_HOST=test-host.example \
SCAMPI_TEST_SSH_USER=scampi-test \
SCAMPI_TEST_SSH_PASSWORD='...' \
cargo test -p scampi-ssh --test live -- --ignored --nocapture
```

Key authentication:

```bash
SCAMPI_TEST_SSH_HOST=test-host.example \
SCAMPI_TEST_SSH_USER=scampi-test \
SCAMPI_TEST_SSH_KEY="$HOME/.ssh/scampi-test" \
SCAMPI_TEST_SSH_PASSPHRASE='...' \
cargo test -p scampi-ssh --test live -- --ignored --nocapture
```

Optional variables:

| Variable | Default | Meaning |
|---|---|---|
| `SCAMPI_TEST_SSH_PORT` | `22` | SSH port |
| `SCAMPI_TEST_SSH_PASSPHRASE` | unset | key passphrase |

The test connects, trusts an unknown test host key inside the temp
`known_hosts`, runs `printf scampi-live` over exec, lists the home directory over
SFTP, and closes the session. It does not modify remote files.

## Live Bitwarden/Vaultwarden test

The test is read-only: it syncs and lists items. It does not create or edit
vault entries.

1. Configure the CLI for cloud or Vaultwarden:

```bash
bw config server https://vault.example.com
bw login
bw unlock
```

2. Export the unlocked session token and run:

```bash
SCAMPI_TEST_BW_SESSION='...' \
cargo test -p scampi-bitwarden --test live -- --ignored --nocapture
```

`SCAMPI_TEST_BW_SESSION` is a secret. Do not put it in shell history, CI logs, or
committed files. The test fails immediately when `bw` is not on `PATH`.

## Live RDP smoke test

RDP is an external GUI process and cannot be asserted headlessly. Run this
manually on a disposable host:

- [ ] Linux with `xfreerdp` installed; start an RDP connection and verify the
      window opens.
- [ ] Linux Wayland session; verify the external window is visible and input
      works.
- [ ] Wrong password shows an authentication error in the tab log.
- [ ] Invalid certificate and “ignore certificate” settings behave as chosen.
- [ ] Fullscreen toggle and disconnect/close cleanup work.
- [ ] Windows with `wfreerdp` installed; repeat the checks.
- [ ] Windows without `wfreerdp`; verify fallback to `mstsc`.
- [ ] Resize/reconnect does not leave a zombie backend process.

Record the backend version, OS, and result. Do not attach screenshots containing
credentials or hostnames.

## Live Vaultwarden checklist

Use a dedicated vault:

- [ ] Cloud login with password only.
- [ ] Cloud login with a 2FA method and code.
- [ ] Self-hosted `https://` URL accepted; `http://` rejected.
- [ ] `bw` missing produces an installation message.
- [ ] A `[Scampi]` secure note is created with sanitized fields.
- [ ] A legacy `[Remmona]` note is imported.
- [ ] A remote field with CR/LF/NUL is ignored and does not reach SQLite.
- [ ] Updated-at conflict chooses the newer side and counts a conflict.
- [ ] Deleting a connection deletes its remote note.
- [ ] Locked/expired session fails with a readable unlock message.

## Reporting

Include:

- OS, Scampi commit, Rust/Qt versions
- server product and version (OpenSSH, Vaultwarden, FreeRDP)
- command executed (without secrets)
- expected and actual result
- relevant log tail with secrets removed

Never include passwords, session tokens, OTP codes, private keys, or full host
fingerprints in a report.
