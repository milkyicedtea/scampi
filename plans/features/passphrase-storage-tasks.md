# SSH passphrase storage and prompt

## Done

- [x] Credential store distinguishes "absent" from a stored empty passphrase;
      `delete_passphrase` removes the entry. Unit tests cover present-empty and
      deletion.
- [x] Bridge exposes `scampi_passphrase_has` / `scampi_passphrase_delete` and
      accepts an empty `scampi_passphrase_set` value.
- [x] SSH layer classifies a missing or wrong passphrase as
      `ERROR_KIND_PASSPHRASE`; all formats supported by `load_secret_key` are
      preserved.
- [x] No pre-emptive passphrase prompt: `MainWindow` connects with the stored
      value (or none) and `TerminalWidget` asks only after the typed error, then
      retries. Jump-host keys go through the same path.
- [x] `PassphraseDialog`: passphrase field, "Salva nel keyring" checkbox,
      store-on-accept and delete-when-unchecked.
- [x] Connection editor: passphrase field and save checkbox (shown with
      "Chiave SSH"); empty + checked records "this key needs no passphrase".
- [x] UI tests for the editor checkbox state and the prompt dialog contract.

## Next

- [ ] Exercise the flow against a live encrypted key with a keyring-enabled
      desktop session (needs Secret Service and a real sshd).
