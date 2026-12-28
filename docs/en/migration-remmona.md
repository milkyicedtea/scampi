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
| Windows | `%LOCALAPPDATA%\Remmona\` | `%LOCALAPPDATA%\Remmona\` (settings in the registry) |

On Linux, the lowercase `remmona` directories used before April 2026 are picked
up when the capitalised ones do not exist. Scampi's own `~/.local/share/Scampi`
and `~/.config/Scampi` directories are renamed to lowercase `scampi` on first
start.

## Run the migration

```bash
scampi-cli migrate
```

Default output includes:

- whether settings were migrated, created, or already loaded
- imported connection/group/tag/tag-link counts
- the copy of the legacy database kept next to `scampi.db`
- the backup of the previous `scampi.db` when it already held data
- the new `scampi.db` path

### Custom paths

```bash
scampi-cli migrate \
  --legacy-data-dir /backup/Remmona \
  --legacy-config-dir /backup/Remmona-config \
  --target-data-dir ~/.local/share/scampi \
  --target-config-dir ~/.config/scampi
```

Use absolute paths. The target directories are created if missing. Nothing is
written into the legacy directories, so a read-only copy works. An unreadable
or non-Remmona database is rejected before anything is written.

## What is imported

### Database

The legacy `remmona.db` is opened read-only. Scampi first writes a consistent
copy of it next to `scampi.db` (for example
`~/.local/share/scampi/remmona.db.bak-20261109-183000`). It then imports:

- groups, including parent IDs and colors
- tags and connection-tag links
- connections with their original IDs, including jump hosts, Bitwarden IDs,
  host fingerprints, RDP fields, timestamps, and error fields
- pinned and dashboard-related columns when present

New columns missing from the old schema are added by the target schema; the
importer supplies safe defaults. The import replaces the target tables in one
transaction, so importing the same database twice does not duplicate rows.

Replacing means connections created or edited in Scampi since the last import,
and host keys learned since, are dropped. When `scampi.db` already holds data,
`migrate` therefore first saves it as `scampi.db.bak-<timestamp>` in the same
directory and prints the path. To keep using that data, close Scampi and rename
the backup to `scampi.db`.

### Settings

`Remmona.conf` (QSettings INI on Linux) is parsed into `config.toml`. Supported
keys include theme, window size, splitter sizes, delete confirmation, Bitwarden
URL/email/SSL settings. Unknown keys are ignored.

Settings migration is one-way and runs only when the target `config.toml` does
not exist. If Scampi already has settings, `migrate` reports them as loaded and
does not overwrite them.

`sync_token` is deliberately not copied from an INI file into TOML and is not
used by Scampi: Bitwarden sync goes through the `bw` CLI session instead.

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
`remmona` service and copies the value forward. This means imported connections
normally work without re-entering saved passwords. On Windows, Scampi reads the
layout Python `keyring` uses there (`conn_1@remmona`, or `remmona` for the most
recently saved entry).

Deleting a saved password or a connection in Scampi also deletes the matching
`remmona` entry. Connection IDs are reused, so a leftover legacy password could
otherwise be offered to a different, newer connection with the same ID.

If the keyring is unavailable, imported connections still work but Scampi asks
for each password or passphrase at connection time.

## What is not imported

- Plain-text `sync_token` from a QSettings INI file.
- QSettings stored in the Windows registry. See the Windows note below.
- External RDP/SFTP state and running tunnels. These are runtime state, not data.

## Windows note

Remmona uses Qt `QSettings("Remmona", "Remmona")`. On Windows that API uses the
registry (`HKEY_CURRENT_USER\Software\Remmona\Remmona`). `scampi-cli migrate`
imports a `Remmona.conf` file when one is present; it does not read the
registry.

The database and keyring credentials still migrate. Without the INI file,
re-enter in Scampi: theme, window size, splitter sizes, delete confirmation, and
the Bitwarden URL, email, cloud and SSL-verification settings.

## Verify

```bash
scampi-cli paths
scampi-cli list
scampi-cli settings
```

`list` prints connection IDs, users, hosts, protocols, and names. It opens the
database read-only, so it is safe to point at a `remmona.db` with `--db`. Start
Scampi and check a non-production SSH connection before using production hosts.

## Rollback

The Python installation is unchanged. To abandon a Scampi migration:

1. Close Scampi.
2. Move or delete the Scampi data/config directories (not the Remmona ones).
3. Re-run `scampi-cli migrate` if desired.

Deleting `scampi.db` does not affect the Remmona database. The legacy copy and
previous-database backups live next to `scampi.db` and can be deleted once the
migration is confirmed.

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
