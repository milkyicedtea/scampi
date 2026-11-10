# P1b — SSH, SFTP, tunnels, keys, and RDP parity

Answer under `## Answers` using the same numbers. Leave an answer blank to accept the default.

## Questions

1. Auth matrix: password, private key (ed25519/RSA/ECDSA, encrypted), and SSH agent. Keep `look_for_keys=False`. Add keyboard-interactive, OpenSSH certificates, or FIDO keys? Default: preserve the current matrix.

2. Host-key flow: load system plus `~/.ssh/known_hosts`; unknown host → modal SHA256 accept with 60 s timeout; save on accept. Keep? Default: preserve.

3. Non-22 ports: Python saves the host key under the bare hostname, so `host:2222` verification is unreliable. Fix or preserve? Default: fix.

4. Known_hosts support: hashed hostnames, multiple key types, `@cert-authority`, revoked keys, and `known_hosts2`? Paramiko’s coverage is the current baseline. Default: match Paramiko first, improve only if cheap.

5. Fingerprint format in DB: SHA256-base64 of raw key bytes. Keep exactly so old DB fingerprints remain comparable? Default: keep exactly.

6. Jump host: Python passes the target’s password/passphrase to the jump host and ignores the jump host’s stored password. Replicate or implement per-host credentials? Default: fix, with migration for existing entries.

7. Connection/exec timeouts: 15 s connect, 5 s info/tmux commands, 30 s default command. Keep? Default: preserve.

8. Keepalive/algorithms: Python uses Paramiko defaults; `russh` defaults differ. What minimum server compatibility is required? Default: match Paramiko’s algorithm set where feasible.

9. SFTP concurrency: Python serializes transfers because Paramiko is not thread-safe. Keep serialization, or allow parallel transfers in Rust? Default: allow a small bounded concurrency, but keep the UI queue.

10. SFTP path safety: reject `..`, absolute entries, and empty names; recursive delete; symlink behavior; preserve permissions and `size_human` rendering? Default: preserve safety rules; define symlink policy explicitly.

11. SFTP browser on Windows: Python uses `pathlib.Path` for remote paths, which is wrong on Windows. Fix or replicate? Default: fix with POSIX path handling.

12. Tunnels: local forward only, `127.0.0.1`, in-memory list, no reconnect/persistence, non-atomic byte counter. Keep? Add remote/dynamic forwarding? Default: preserve local-only behavior.

13. Key manager: keep generation of ed25519/RSA/ECDSA, OpenSSH/PEM private-key output, `.pub`, import/export/delete, and managed-directory restriction? Default: preserve.

14. Key fingerprints: Python displays Paramiko’s MD5 colon fingerprint. Preserve for UI compatibility, or switch to SHA256? Default: show SHA256 for new keys; keep MD5 only where old data requires it.

15. Keyring naming must match for migration: service `remmona`, accounts `conn_{id}`, `key_{path with /→_}`, `secret_{name}`, plus `bw_*`. Confirm. Default: exact match.

16. Keyring failure semantics: no encrypted local fallback; prompt every time. Keep? Read-back verification after write? Default: preserve both.

17. `sync_token` is legacy QSettings/keyring state, not used by Bitwarden. Migrate, ignore, or delete? Default: migrate and ignore.

18. Honor `~/.ssh/config`? Python/Paramiko does not. Keep that limitation? Default: keep.

19. Proxy support? Python `requests` honors environment proxies; SSH does not. Keep. Default: keep.

20. Keep Linux `xfreerdp` argv exactly: `/args-from:file:` on `/dev/shm`, 0600, 2 s cleanup, VAAPI-disable env, `/cert:tofu|ignore`, `/sec`, `/network`, `/d:.`, `/auth-pkg-list:!kerberos`? Default: preserve.

21. Keep Windows `mstsc` + UTF-16/BOM `.rdp` + DPAPI `password 51:b:` + temp cleanup + CredSSP mapping? Default: preserve.

22. Keep the exact `ERRCONNECT_*`/`ERRINFO_*` classification tables and Italian messages, including “best effort” exit codes? Default: preserve byte-for-byte.

23. Keep the Wayland→X11 clipboard bridge (`wl-paste --watch xclip`) and `wmctrl`/`xdotool` fullscreen toggle? Default: preserve.

24. Keep RDP reachability as pure TCP, and SSH reachability as an unauthenticated handshake with fake credentials every 20 s? The latter can trigger fail2ban/log noise. Default: keep fingerprint checks but make the fake-auth probe opt-in.

25. Keep RDP password source: keyring `conn_{id}`, otherwise prompt; no domain credential manager? Default: preserve.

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
24.
25.