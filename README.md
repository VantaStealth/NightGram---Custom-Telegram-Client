# NightGram

A customized Telegram Desktop client for Windows, built on top of [AyuGram Desktop](https://github.com/AyuGram/AyuGramDesktop) (itself a fork of [Telegram Desktop](https://github.com/telegramdesktop/tdesktop)). It talks to the normal Telegram servers using the standard MTProto protocol.

## What NightGram adds

- **Extensions & Automator** - embedded JavaScript engine (QuickJS-ng). Drop `.js` files into `tdata/nightgram/scripts/` and they hot-reload automatically. Custom commands, menu actions, message hooks, live theming. No rebuild needed. See `docs/NIGHTGRAM.md`.
- **Send folders** - folders are zipped automatically on send, and NightGram users can download them straight back as a folder.
- **Large files** - oversized files/folders are split into parts, shown as one unified message in NightGram, and reassembled with SHA-256 verification on download.
- **Pause / resume** - checkpoints are saved after every part; transfers pause on network loss and resume after restart. Temp-space strategy adapts to free disk space.
- **Faster transfers** - more parallel MTProto connections and deeper request pipelines.
- **Contact cleanup** - one-click "Delete Chat & Contact" when a contact joins Telegram.
- **Inactive chats** - old chats collapse into a "More" drawer and come back when they become active.
- **Local Premium & no ads**, custom app icon, custom window title.

Everything inherited from AyuGram (ghost mode, message history, filters, etc.) remains available.

### Real-World Speeds (Uzbekistan → Amsterdam DC2/DC4)

| Setup | Phone Hotspot (4G/LTE) | Home Fiber (100+ Mbps) | Notes |
| :--- | :--- | :--- | :--- |
| **Normal Telegram (No Premium)** | ~1–3 MB/s | ~2–5 MB/s | Hit by Telegram's server-side `FLOOD_PREMIUM_WAIT` account cap |
| **Normal Telegram (With Premium)** | ~4–10 MB/s | ~12–35+ MB/s | No server throttle; limited by single-stream ramp-up on ~100ms ping |
| **NightGram (No Premium)** | ~2–5 MB/s | ~4–10 MB/s | **~1.5x–2.5x** faster/smoother; eliminates client-side slow-start, but **cannot bypass** Telegram's server-side account cap (so not 9x) |
| **NightGram (With Premium)** | ~5–12 MB/s (maxed) | ~20–50+ MB/s (maxed) | **~2x–4x** faster on high-ping routes; 8–15 DC streams + 24–90 MB pipeline saturates your ISP's Amsterdam route |

## Building

NightGram is built for Windows x64 using GitHub Actions (`.github/workflows/build-windows.yml`, "Run workflow"). For local builds follow [docs/building-win.md](docs/building-win.md).

By default the build uses the public Telegram Desktop API credentials. For regular use, get your own `api_id` / `api_hash` at https://my.telegram.org and add them as repository secrets `TDESKTOP_API_ID` and `TDESKTOP_API_HASH`.

## License & credits

NightGram is free software under the **GNU GPL v3** (see [LICENSE](LICENSE) and [LEGAL](LEGAL)), as required by its upstream projects. Original copyright belongs to The Telegram Desktop Authors and the AyuGram authors; NightGram modifications are released under the same license. The source of any distributed build must remain available.

NightGram is an unofficial client and is not affiliated with Telegram.