# P1a — UI and terminal parity

Answer under `## Answers` using the same numbers. Leave an answer blank to accept the default.

## Questions

1. UI fidelity: pixel-identical at the same font/DPR, or same layout and interactions? Do you require QSS stylesheet parity, or is equivalent CSS/QML styling enough? Default: same layout/interactions; QSS parity where Qt is kept.

2. If Qt: Widgets or QML? Which binding/library? What is the fallback if QtWebEngine/QWebChannel bindings are incomplete? Default: Widgets through a C++ shim for parity; QML only if UI must be pure Rust.

3. Reuse the 26 Lucide-style SVGs, Inter, JetBrains Mono, Catppuccin palettes, and `remmona.svg`/`.ico` as-is? Default: yes, with license notices.

4. Runtime theme switch: keep the terminal theme frozen at widget creation plus the “next terminal sessions” toast, or implement live xterm.js retheming through JS? Default: preserve current behavior.

5. Keep the custom-painted widgets exactly: sidebar delegate, dashboard cards, `FlowLayout`, `StatsBar` sparklines, `TabLabel`, toast, and network chips? Default: preserve.

6. HiDPI: preserve DPR-aware SVG rendering and cached pixmaps? Default: yes.

7. Native menu bar/status bar, or webview-rendered chrome? The Python app uses native Qt widgets throughout. Default: native.

8. Keep all strings Italian-only, or introduce i18n? If i18n, Italian remains default. Default: Italian-only for parity.

9. Accessibility/keyboard navigation: the current app has shortcuts but no explicit accessibility layer. Required now? Default: port existing shortcuts only.

10. Single-instance enforcement? Python has none; two instances can race on SQLite, keyring, and Bitwarden. Default: add a lock only if data safety requires it.

11. Keep window geometry/splitter persistence defaults: 1200×800, minimum 900×600, sidebar 180–400? Default: yes.

12. Linux display server: `main.py` defaults to `xcb`, while `install.sh` sets Wayland. Which is the supported target? Default: Wayland primary, X11 fallback.

13. Keep the XWayland/QWebEngine pre-warm hack and window-positioning workarounds for popups/toasts? Default: preserve until proven unnecessary.

14. If xterm.js: keep the same JS assets and port the bridge to the chosen webview, or rebuild the HTML/bridge? Default: reuse assets and port only the bridge.

15. Keep the exact input semantics: Ctrl+V sends `^V` for text; Ctrl+Shift+V and the menu paste text; images/files upload? Default: preserve.

16. Keep 16 ms output batching and base64 `writeData`? Add backpressure/limits for floods? Python buffers are currently unbounded. Default: preserve batching, add bounded buffers.

17. Resize: keep PTY-only resize with no historical reflow? Default: preserve.

18. Keep scroll priority exactly: remote mouse-reporting → tmux copy-mode → local scrollback, with suppression of alternate-screen/mouse sequences? Default: preserve.

19. Keep tmux detection (`which tmux`, version ≥ 2.4, `new-session -As remmona-{id}`), copy-mode commands on a separate exec channel, coalescing, and diagnostics? Default: preserve.

20. Keep `/proc`-based stats, `/etc/os-release`, `who` polling, 1 s stats and 30 s users? What should happen for non-Linux remotes? Default: preserve on Linux; hide sections when data is unavailable.

21. Paste upload: keep the 32 MiB limit, 7-day prune, `~/.cache/remmona/paste`, 0700/0600, filename rules, image → PNG, and max 10 drag files? Default: preserve.

22. Clipboard image decoding and Wayland/X11/Windows behavior: which crates, and must it match Qt’s `image/png` plus `hasImage()` fallback? Default: match behavior; use `arboard` plus `image` unless a gap appears.

23. Keep session restore from `last_session.json` 400 ms after startup, SSH only, prompting for missing credentials? Default: preserve.

24. Keep the 1 s `session_closed` delay after EOF and the 500 ms thread wait on disconnect? Default: preserve.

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