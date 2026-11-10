# Migrating from Remmona

Scampi is intentionally separate from the Python Remmona installation. The
migration command reads the old files, writes new Scampi files, and leaves the
Python database untouched.

## Before migrating

1. Close Remmona and Scampi.
2. Make your own backup of the Remmona data and config directories.
3. Confirm the old paths:

```bash
scampi-cli paths
```

The default locations are:

| Platform | Remmona data | Remmona config |
|---|---|---|
| Linux | `~/.local/share/Remmona/` | `~/.config/Remmona/` |
| Windows | `%APPDATA%\Remmona\` | `%APPDATA%\Remmona\` |

## Run the migration

```bash
scampi-cli migrate
```

Default output includes:

- whether settings were migrated, created, or already loaded
- imported connection/group/tag/tag-link counts
- the timestamped backup of the legacy database
- the new `scampi.db` path

### Custom paths

```bash
scampi-cli migrate \
  --legacy-data-dir /backup/Remmona \
  --legacy-config-dir /backup/Remmona-config \
  --target-data-dir ~/.local/share/Scampi \
  --target-config-dir ~/.config/Scampi
```

Use absolute paths. The target directories are created if missing.

## What is imported

### Database

The legacy `remmona.db` is opened read-only. Scampi copies it first to a sibling
backup named like `remmona.db.bak-20261109-183000`. It then imports:

- groups, including parent IDs and colors
- tags and connection-tag links
- connections, including jump hosts, Bitwarden IDs, host fingerprints, RDP
  fields, timestamps, and error fields
- pinned and dashboard-related columns when present

New columns missing from the old schema are added by the target schema; the
importer supplies safe defaults. The import replaces the target tables in one
transaction, so importing the same database twice does not duplicate rows.

### Settings

`Remmona.conf` (QSettings INI on Linux) is parsed into `config.toml`. Supported
keys include theme, window size, splitter sizes, delete confirmation, Bitwarden
URL/email/SSL settings. Unknown keys are ignored.

Settings migration is one-way and runs only when the target `config.toml` does
not exist. If Scampi already has settings, `migrate` reports them as loaded and
does not overwrite them.

`sync_token` is deliberately not copied from an INI file into TOML. Secrets must
not be written to plain-text configuration. If Remmona stored it in the OS
keyring, the Rust credential layer reads the legacy service on demand.

### Session restore

If `last_session.json` exists in the legacy config directory and the target does
not already have one, `scampi-cli migrate` copies it to the Scampi config
directory. The next start can reopen those SSH connections after prompting for
missing credentials.

An existing Scampi session file is kept. Remove it before migration if you want
to replace it with the Remmona list.

### Keyring credentials

Password and passphrase entries use the same account names as Remmona. Scampi
first reads its own `scampi` keyring service. On a miss it reads the legacy
`remmona` service, copies the value forward, and leaves the legacy entry in
place. This means imported connections normally work without re-entering saved
passwords.

If the keyring is unavailable, imported connections still work but Scampi asks
for each password or passphrase at connection time.

## What is not imported

- Plain-text `sync_token` from a QSettings INI file.
- QSettings stored in the Windows registry. See the Windows note below.
- External RDP/SFTP state and running tunnels. These are runtime state, not data.

## Windows note

Remmona uses Qt `QSettings("Remmona", "Remmona")`. On Windows that API normally
uses the registry. `scampi-cli migrate` imports a `Remmona.conf` file when one is
present; it does not read the registry.

The database and keyring credentials still migrate. Re-enter the few interface
preferences (theme, window size, splitter sizes, confirmation) in Scampi if the
INI file is absent. The migration guide is intentionally explicit about this
limitation rather than reading registry values without a tested encoding.

## Verify

```bash
scampi-cli paths
scampi-cli list
scampi-cli settings
```

`list` prints connection IDs, users, hosts, protocols, and names. Start Scampi
and check a non-production SSH connection before using production hosts.

## Rollback

The Python installation is unchanged. To abandon a Scampi migration:

1. Close Scampi.
2. Move or delete the Scampi data/config directories (not the Remmona ones).
3. Re-run `scampi-cli migrate` from a chosen backup if desired.

Deleting `scampi.db` does not affect the Remmona database or its backups.

## Troubleshooting

### “legacy database does not exist”

The path is wrong or Remmona never created a database there. Check `scampi-cli
paths` and pass `--legacy-data-dir` explicitly.

### “missing required table: connections”

The selected file is not a Remmona database. Do not point the importer at an
arbitrary SQLite file.

### Settings were not imported

A Scampi `config.toml` already exists. Move it aside and re-run, or edit the TOML
directly. Do not delete the Remmona config.

### Passwords are requested again

The keyring service is unavailable, or the old entries used a different account
name. Check the Secret Service/libsecret session on Linux.

### The new database is empty

The migration reports “legacy DB not found” when the file is missing. Confirm the
legacy directory and rerun with an explicit `--legacy-data-dir`.
