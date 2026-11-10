# P1d — Source quirks that need a preserve/fix decision

Answer `Preserve` or `Fix` (with a short note) under `## Answers`. Leave blank to accept the default.

Quirks already covered by another file are not repeated here: bare-hostname known_hosts (P1b Q3), jump-host credentials (P1b Q6), Bitwarden push-then-pull (P1c Q12), `push_single` (P1c Q14), omitted sync fields (P1c Q13), tags/group nesting (P1c Q3), Windows SFTP paths (P1b Q11), MD5 fingerprints (P1b Q14), frozen terminal theme (P1a Q4), and Tailscale auto-down (P1c Q23).

## Questions

1. Group collapse state is never preserved: `is_expanded = group.id in expanded_groups or True` in `ConnectionListWidget.refresh`. Default: fix.

2. The sidebar tree uses `InternalMove`, but no `dropEvent` writes to the DB, so visual drag-and-drop moves are not persisted. Default: fix, or disable dragging.

3. `ConnectionDialog` is constructed without `settings`, so it always uses the dark palette even in light theme. Default: fix.

4. `_ensure_bw_session_interactive` restores the override cursor in `except` and again in `finally`. Default: fix.

5. `ConnectionDialog._test_connection` performs a blocking TCP connect (up to 5 s) on the UI thread. Default: fix with a worker.

6. Deleting a connection or importing JSON does not close existing tabs pointing at removed IDs. Default: fix.

7. Duplicating a connection does not copy its password/passphrase. Default: preserve; credentials are secrets, not metadata.

## Answers

1.
2.
3.
4.
5.
6.
7.