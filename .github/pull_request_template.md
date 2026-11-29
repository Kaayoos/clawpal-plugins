## What this changes

<!-- A new plugin, an update (which version, what's new), or the catalog itself. -->

## Checklist

- [ ] The folder is `plugins/<id>/` and `id` in `plugin.json` matches it.
- [ ] Source only: `src/*.c` and headers. No binaries, no generated `.clawpal-plugin` or `.elf`.
- [ ] `plugin.json` has `name`, `version`, `author`, `license` (open source), `api`, `permissions` and `domains`.
- [ ] Every internet address the plugin reaches is in `domains`, with a `why` a user can understand.
- [ ] No tracking, analytics or advertising; nothing about the user leaves the display except what the plugin's purpose needs and `domains` says.
- [ ] It never asks for or collects passwords, tokens or other credentials, and reads nothing it doesn't need.
- [ ] No crypto mining, no hidden background work, no code downloaded and run at runtime.
- [ ] An update raises `version` (CI checks this).
- [ ] `README.md`, `LICENSE` and a pixel-art `icon.png` are in the folder.
- [ ] It looks right in the simulator on 800 × 480, 480 × 480 and 320 × 240 in all four looks (CI attaches the screenshots; commit them into `screenshots/`).
- [ ] I tried it on a real display (which board?): ________
- [ ] I wrote this, or may contribute it under its licence.
