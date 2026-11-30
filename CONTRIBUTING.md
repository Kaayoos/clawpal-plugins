# Contributing a plugin

Thanks for building something for ClawPal. A plugin in this catalog runs as native code with the
display's full privileges on other people's desks, so every one is reviewed by a person before it
gets in, and every update is reviewed again. These rules are what that review checks. CI checks
what a machine can (marked **CI**).

## Submitting

1. Open an issue with the [plugin idea template](.github/ISSUE_TEMPLATE/plugin_idea.yml) first
   if you'd like a "yes, we'd take that" before you build it. Not required.
2. Fork this repository and add `plugins/<id>/`:
   - `plugin.json`, the manifest (below);
   - `src/*.c` and `src/*.h`, the source;
   - `icon.png`, pixel art: square, 32 to 256 pixels, readable small;
   - `README.md`: what it does, what it connects to and why, its settings;
   - `LICENSE`;
   - optionally `tests/host_test.c` (checks that run on a PC) and `simulator/scene.c` (what the
     simulator feeds it; see ISS Tracker's).
3. Build and try it on a real display (`python plugin.py run plugins/<id>` from the SDK), and
   run the checks: `python tools/catalog.py check <id>`, and `python tools/simulate.py
   plugins/<id> --clawpal <ClawPal checkout>` for the screenshots.
4. Open a pull request and fill in its checklist. CI builds the plugin, posts what it imports and
   attaches screenshots on every screen size and look. Commit those screenshots into
   `plugins/<id>/screenshots/`.
5. A reviewer reads the source. When it's merged, the owner approves the catalog release and it
   appears in the catalog, signed.

Use your own Git identity. Submit only work you wrote or may contribute under the licence you
choose.

## The manifest

`plugin.json` is the SDK's file (`plugin.py new` makes one) with four more fields:

```json
{
  "id": "iss_tracker", "name": "ISS Tracker", "version": "1.0.0", "author": "Your name",
  "license": "MIT",
  "api": "1.0",
  "sources": ["src/iss_tracker.c", "src/orbit.c"],
  "permissions": ["network", "storage", "settings"],
  "domains": [{"host": "api.wheretheiss.at", "why": "The ISS's position every 5 seconds while the app is on screen."}],
  "icon": {...}, "settings": [...], "strings": {...}
}
```

- `id`: 2 to 13 of `a-z 0-9 _`, starting with a letter, the same as the folder's name. **CI**
- `version`: `major.minor.patch`. **CI**
- `license`: an open-source SPDX id: MIT, Apache-2.0, BSD-2-Clause, BSD-3-Clause, ISC, Zlib,
  MPL-2.0, LGPL-2.1-or-later, LGPL-3.0-or-later, GPL-2.0-or-later, GPL-3.0-or-later, Unlicense
  or 0BSD. Ask in an issue for another OSI-approved one. **CI**
  ClawPal's [plugin exception](https://github.com/Kaayoos/clawpal/blob/main/LICENSES/Plugin-exception.txt)
  lets a plugin built against the SDK use any of these, although ClawPal itself is GPLv3.
- `api`: the plugin API version it's written for. Its major must be the SDK's, and every
  function it imports must exist in that minor. **CI**
- `permissions`: `network`, `storage`, `settings`, `autoload`, each only if used, and each
  matching what the code imports. **CI**
- `domains`: every host it talks to, each with a `why` in plain words. Users read this before
  they install. **CI** (against the addresses in the source)

## The review rules

A plugin is refused, or pulled later, if it breaks one of these.

1. **No tracking.** No analytics, telemetry, advertising, fingerprinting or "phone home". Send
   only what the plugin's purpose needs, only to the domains it declares. The user's place, Wi-Fi
   details or anything else about them never go anywhere the user wouldn't expect from the
   README.
2. **Every domain declared and shown to users.** All of them, with a truthful `why`. No URLs
   built at runtime from fetched data to reach undeclared hosts, no redirect chains to elsewhere,
   no IP addresses. **CI** checks the literal addresses; the reviewer checks the rest.
3. **No collecting credentials.** A plugin never asks for passwords, tokens, keys or codes, and
   never reads what isn't its own: not the Wi-Fi password, not the pairing token, not other
   plugins' storage, not NVS by address. A plugin that needs an account with a service isn't for
   this catalog yet.
4. **No crypto mining**, and no other hidden work: nothing that burns CPU, memory or network the
   user can't see. Fetch only while the page is on screen unless the plugin's purpose needs
   otherwise (and its README says so). Be gentle with free APIs: keep to their rate limits.
5. **Open source.** The full source is here, under the licence in `plugin.json`. No binary blobs,
   no obfuscated code, nothing downloaded and run at runtime. **CI** builds from this source
   only; the folder may hold only source, text and PNG files.
6. **Size.** A package is at most 258,048 bytes (one display slot), **CI**. Keep it well under:
   the reviewer will ask about anything over 128 KB. RAM is shared with the display: free what
   you allocate in `destroy`, and fail gracefully when `malloc` returns NULL.
7. **Behaves on every display.** It reads the screen size from the SDK and works on 800 × 480,
   480 × 480 and 320 × 240 and in all four looks, with colours from `cp_color`, **CI** renders
   them all. It survives no Wi-Fi, a slow or failing server and garbage replies without crashing,
   and says so on screen.
8. **Respects the flash.** Write storage rarely (minutes apart, not every update).
9. **Honest about itself.** The name, description, icon and README say what it does. No pretending
   to be part of ClawPal's own UI, no fake system prompts.

## Updates

An update is a pull request that changes the plugin's folder **and raises `version`**. **CI**
refuses a code change without a higher version, and the release refuses to publish a different
build under a version that's already out. The reviewer looks at the diff; a new domain or
permission gets a closer look and is called out in the pull request. Screenshots and README-only
changes don't need a new version.

The catalog lists the latest version of each plugin. Earlier versions stay downloadable from the
catalog release, but a client is only offered the latest.

## When something goes wrong

- **A bug**: open an issue with the [bug template](.github/ISSUE_TEMPLATE/bug_report.yml).
- **A plugin misbehaving on purpose** (tracking, stealing data): report it privately through the
  repository's **Security** tab, not in a public issue.
- **Pulling a version**: the owner adds it to [`revoked.json`](revoked.json) (format in
  [README.md](README.md#pulling-a-bad-version)); the next catalog release drops it and lists it
  as revoked, so clients can refuse it and warn about installed copies.
