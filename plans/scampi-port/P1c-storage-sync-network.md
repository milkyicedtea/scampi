# P1c — Storage, settings, Bitwarden, and network parity

Answer under `## Answers` using the same numbers. Leave an answer blank to accept the default.

## Questions

1. Same SQLite schema/table/column names, or a new normalized schema with import? Default: same schema for drop-in migration.

2. SQLAlchemy stores booleans as 0/1 and timestamps as SQLite DATETIME text; `updated_at` uses `CURRENT_TIMESTAMP` while `last_connected_at` uses local `datetime.now()`. Must Rust match this mixed timezone behavior? Default: match what the real DB contains; verify before sharing.

3. Keep unused schema: `tags`, `connection_tags`, `groups.parent_id`, and `get_connections_by_group`? Tags are in export/Bitwarden but have no UI and are not pulled; nested groups are invisible because only root groups load. Default: keep schema for compatibility; add no UI.

4. Export/import JSON: preserve exact field names, `to_dict()` datetimes, tag names, explicit IDs, and the fact that import drops `last_connected_at`, `last_error`, `created_at`, and `updated_at`? Default: preserve format; document the dropped fields.

5. Settings keys to migrate: `theme`, `bitwarden_verify_ssl`, `window_width`, `window_height`, `splitter_sizes`, `confirm_delete`, `bitwarden_cloud`, `bitwarden_url`, `bitwarden_email`, plus legacy `sync_token`. Any others? Default: migrate exactly these.

6. Paths: exact `Remmona` capitalization (`~/.local/share/Remmona`, `~/.config/Remmona`, `%APPDATA%\Remmona`) and legacy lowercase migration? Rust `directories` defaults differ. Default: explicit paths plus legacy migration.

7. Logging: rotating `remmona.log`, 5 MiB × 3, same format, 0600; console only WARNING+? Default: preserve.

8. Permissions hardening: 0700 dirs; 0600 DB/log/`device_id`/`last_session.json`; Windows ACL skip. Default: preserve.

9. DB access model: `rusqlite` on a dedicated thread vs `sqlx`; WAL or the current default journal? Must Python and Rust never run concurrently? Default: `rusqlite` + single writer; no dual-run guarantee.

10. Bitwarden crypto: reimplement exactly — PBKDF2-SHA256 only, 600k default, clamp 100k–2M, HKDF-Expand, AES-256-CBC + HMAC-SHA256, type-2 CipherString only, MAC mandatory? Default: exact reimplementation.

11. Keep endpoints/headers/device ID/deviceType/client ID/2FA provider handling/refresh/session TTLs (55 min RAM, 180 days disk)? Default: preserve.

12. Keep sync semantics exactly: pre-fetch remote, push all local, then pull; no conflict resolution; no deletion propagation; remote fields win after push? Default: preserve unless you want a data-safety fix.

13. Keep omitted sync fields (`rdp_security`, `jump_host_id`, `host_fingerprint`, `last_error*`, `last_connected_at`) or fix those gaps? Default: fix `rdp_security` and jump-host references; keep local-only fields local.

14. `push_single` has no pre-fetch, so an empty local keyring can erase a remote password. Preserve or fix? Default: fix with a pre-fetch or merge.

15. Keep `[Remmona] ` item prefix, Secure Note type 2, JSON notes, and password/passphrase encrypted inside notes? Default: preserve.

16. Share keyring session/device ID with Python, or isolate the Rust client to avoid refresh-token invalidation? Default: isolate after one-time migration.

17. Keep Argon2 unsupported, or add it? Keep no conflict resolution, or implement revisions? Default: keep both unsupported for parity; document.

18. TLS backend: rustls or native-tls? Keep `verify_ssl` opt-out and its warning? Honor proxy env? Default: rustls; keep opt-out; honor proxy env.

19. Keep the self-hosted-only SSL checkbox behavior, including the hidden-but-stateful checkbox when switching cloud/self-hosted? Default: fix so cloud always verifies.

20. Reachability: keep 20 s polling + raw netlink with 2 s debounce + 10 workers + 2.5 s timeout + cache dedup? Default: preserve, except the fake-auth probe decision in P1b Q24.

21. Network strip: keep `ip -j addr`/`ip -j route show default` parsing rules (UP flags, metric order, primary IPv4, VPN prefixes) and UDP fallback? Default: preserve.

22. Tailscale: keep CLI shell-outs, 10 s polling, `up` with no flags, `needs_login` message, `sudo -n` → `pkexec` escalation, and synchronous `down` on app close? Default: preserve.

23. Is auto-`tailscale down` on exit desired? It is surprising and currently skipped if a password is needed. Default: preserve, but make it configurable.

## Answers

1.
2.
3.
4.
5.
6.
7.
8.
9.
10.
11.
12.
13.
14.
15.
16.
17.
18.
19.
20.
21.
22.
23.