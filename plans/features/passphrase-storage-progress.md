# SSH passphrase storage — progress

## 2026-11-10

- Problem: an empty passphrase could not be told apart from "no entry", so
  unencrypted keys prompted on every connection; the editor had no way to
  remove a stored passphrase; and jump-host keys never prompted.
- Storage now has three states: absent, present-empty ("key needs none") and
  present-secret. `has_passphrase` drives the editor checkbox; returning the
  empty string from `passphrase()` is intentional.
- Behaviour is on demand: `MainWindow` no longer asks before connecting.
  `load_private_key` wraps `russh::keys::load_secret_key`, keeping PPK/PKCS#5/
  PKCS#8 support, and returns a typed `PassphraseRequired` when the key is
  encrypted and the secret is missing or wrong. The worker stores
  `ERROR_KIND_PASSPHRASE`; `TerminalWidget` emits `passphraseRequired` after
  leaving the poll callback, and `MainWindow` opens `PassphraseDialog`, updates
  the keyring and retries the session.
- Both keys (target and jump host) are identified from the key path in the
  error; the retry updates whichever failed.
- Editor: passphrase field appears only for SSH + "Chiave SSH"; the checkbox is
  checked for a stored entry or a typed value. Unchecked on save deletes the
  entry; checked + empty stores the "no passphrase" marker.
- Tests: `scampi-credentials` parity tests (empty marker, delete), `scampi-ssh`
  unit test (missing/wrong vs correct passphrase), Qt tests
  `dialogTracksPassphraseSaveChoice` and `passphraseDialogReturnsEnteredSecret`.
