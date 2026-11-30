# ClawPal plugins

The catalog of plugins for [ClawPal](https://github.com/Kaayoos/clawpal), the ESP32-S3 desk
display. A plugin is a small native app that the display loads from its own flash and runs by
itself, PC on or off, much like a Flipper Zero external app. Every plugin here is open source,
was reviewed before it got in, and is built by this repository's CI from the source you can read
here. The display checks the catalog's signature before it calls a plugin verified.

| Plugin | What it does |
| --- | --- |
| [ISS Tracker](plugins/iss_tracker) | The International Space Station live on a pixel-art map, and when it next passes over you |

![ISS Tracker](plugins/iss_tracker/screenshots/800x480-crab-app.png)

## Installing a plugin

You need ClawPal firmware and a PC app with plugin support. A display has six plugin slots.

**From the catalog.** In the PC app, open **Settings > Plugins** and click **Browse plugins**,
which opens this catalog. Download a plugin's `.clawpal-plugin` from the
[catalog release](https://github.com/Kaayoos/clawpal-plugins/releases/tag/catalog) and install it
from a file as below. Once the catalog key is set up, catalog plugins carry its signature and
need no Trust tap on the display; until then they install as unverified, like any file. A
gallery inside the PC app comes later.

**From a file.** Settings > Plugins > Install plugin from file in the PC app, or with the SDK:

```
python plugin.py install iss_tracker-1.0.0.clawpal-plugin
```

A plugin that isn't from the catalog is unverified: the PC app warns first, and the display asks
you to tap **Trust** the first time you open it. A plugin is native code with the display's full
privileges (it could read your Wi-Fi password), so install only what you'd install on your PC.
The catalog's review is what makes the difference; ClawPal's [docs/PLUGINS.md](https://github.com/Kaayoos/clawpal/blob/main/docs/PLUGINS.md)
explains the trust model and its limits honestly.

Remove a plugin from the PC app's Plugins page or on the display (long-press its tile, **Info**,
**Remove**).

## Writing one

Start with the SDK in ClawPal's repository (`plugins/sdk`, and `docs/FIRST-PLUGIN.md` there),
read [ISS Tracker's source](plugins/iss_tracker/src/iss_tracker.c), which is written as a guided
example (layout, drawing, sprites, networking, animation, settings and storage), then see
[CONTRIBUTING.md](CONTRIBUTING.md) for how to submit it and the review rules.

## What's in this repository

```
plugins/<id>/
  plugin.json        the manifest: id, name, version, author, licence, API version, permissions, domains, settings, strings
  src/*.c, src/*.h   the source (never binaries: CI builds them)
  icon.png           pixel art, square, 32 to 256 pixels
  README.md, LICENSE
  screenshots/       from the ClawPal simulator, 3 screen sizes x 4 looks
  simulator/scene.c  optional: what the simulator feeds the plugin (otherwise: open, Trust, wait)
  tests/host_test.c  optional: checks that run on a PC
revoked.json         versions pulled from the catalog
sdk.json             THE SDK SETTING: which ClawPal ref CI builds against
tools/catalog.py     the checks and the release steps
tools/simulate.py    renders a plugin in ClawPal's simulator
tests/               checks of the tools themselves
```

`plugin.json` is the file the SDK's `plugin.py build` reads; the catalog adds `license`, `api`,
`permissions` and `domains` to it, which the SDK ignores. (The display's own "manifest" is the
JSON inside a built package, written by `plugin.py`.)

| `permissions` | Meaning | Checked against |
| --- | --- | --- |
| `network` | fetches from the internet | imports `cp_http_get`; needs `domains` |
| `storage` | keeps values on the display | imports `cp_store_set` / `cp_store_erase` |
| `settings` | has settings on the PC app's Plugins page | `settings` in `plugin.json` |
| `autoload` | may open itself | `"autoload": true`, `cp_open` |

`domains` lists every host the plugin talks to, each with a `why` that the PC app shows before
installing: `{"host": "api.wheretheiss.at", "why": "…"}`. CI fails a plugin whose source contains
an address that isn't declared.

## How CI checks a pull request

[`check.yml`](.github/workflows/check.yml), for each plugin the pull request changes:

1. **Build** in ClawPal's own pinned container (`espressif/idf:v5.5.2@sha256:05cbfc42…`, the
   same digest as ClawPal's release build), with the SDK from the ref in `sdk.json`. The SDK
   refuses any call the plugin API doesn't export.
2. **Check** the manifest, the files (source, text and PNG only), the licence, the declared
   domains against the source, the package size (a slot holds 258,048 bytes), the API version
   against what the plugin actually imports, and that an update raises the version.
3. **List what it imports**, grouped for the reviewer (network: yes, storage: yes, …), in the
   run's summary and as a comment on the pull request.
4. **Run its host tests**, if it has `tests/host_test.c`.
5. **Render it in the ClawPal simulator** on 800 × 480, 480 × 480 and 320 × 240 in the crab,
   studio, crabv2 and crastudio looks, and attach the screenshots to the run.

Locally, with ESP-IDF 5.5.2's Python (or any Python 3.10+ with `cryptography` and, for the
simulator, `ziglang`) and a ClawPal checkout:

```
python tools/catalog.py check iss_tracker
python tools/catalog.py build iss_tracker --sdk <ClawPal checkout>
python tools/catalog.py report iss_tracker --sdk <ClawPal checkout>
python tools/catalog.py host-tests iss_tracker
python tools/simulate.py plugins/iss_tracker --clawpal <ClawPal checkout>
python tests/test_catalog.py --sdk <ClawPal checkout>
```

`build` needs `xtensa-esp32s3-elf-gcc` (an ESP-IDF 5.5.2 shell, or `CLAWPAL_XTENSA_GCC`); the
SDK carries cJSON's header itself. `simulate.py` builds ClawPal's simulator with the plugin
from where it is (`build.py --plugin`) and changes nothing in the checkout.

### The SDK ref

CI takes the SDK and the simulator from ClawPal's main repository at the ref in
[`sdk.json`](sdk.json), the one place to change. It says `main` today; **ClawPal's plugin SDK
isn't on `main` yet, so CI can't build until it is**. When ClawPal ships a release with the
SDK, set `ref` to that release's tag (for example `v0.16.0`) so every build uses a fixed SDK, and
raise it when a plugin needs a newer API.

## The catalog

After a merge to `main`, [`release.yml`](.github/workflows/release.yml) builds every plugin from
the merged source, waits for the owner's approval, signs, and publishes on this repository's
`catalog` release:

| File | What it is |
| --- | --- |
| `index.json` | Every plugin: `id`, `name`, `version`, `author`, `license`, `api`, `size` and `sha256` of the signed package, `elf_sha256`, `url`, `icon`, `description` (per language), `permissions`, `domains`, `source`; plus `revoked`, `serial`, `generated` and `key` |
| `index.json.sig` | 64 bytes: ECDSA P-256 (raw r ‖ s) over the SHA-256 of `index.json`'s exact bytes |
| `<id>-<version>.clawpal-plugin` | The package, signed over its manifest with the same key (the signature the display checks) |
| `<id>.png` | The icon |

A client checks `index.json.sig` with the catalog public key, refuses an index whose `serial` is
lower than one it has seen (so an old, validly signed index can't be replayed to hide a
revocation), checks each package's `sha256` before installing, and lets the display check the
package's own signature. A version once published never changes: CI refuses to publish a
different ELF under the same version, and reuses the published package byte for byte.

### Pulling a bad version

Add it to [`revoked.json`](revoked.json) in a pull request and merge it:

```json
{
  "format": 1,
  "revoked": [
    {"id": "iss_tracker", "version": "1.0.0",
     "elf_sha256": "<the ELF's SHA-256, from index.json>",
     "reason": "Crashes on 320 x 240 displays", "date": "2026-12-01"}
  ]
}
```

The next release leaves that version out of the index and lists the entry under `revoked`, for
clients (the PC app) to refuse it and to warn about copies already installed (matched by
`elf_sha256`, the same hash the display pins trust to). Ship a fixed version with a higher
`version` at the same time, or the plugin simply disappears from the catalog until there is one.

### Publishing the catalog: what the owner sets up once

The plugin key is not the firmware signing key: losing or rotating one never touches the other.
Create it on an offline machine (ClawPal's docs/PLUGINS.md, "Verified plugins") and keep the
private half off every server except this one secret:

```
openssl ecparam -name prime256v1 -genkey -noout -out clawpal-plugin-catalog.pem
openssl ec -in clawpal-plugin-catalog.pem -pubout -out clawpal-plugin-catalog.pub.pem
```

Put its public point into the firmware's `catalog_keys` (docs/PLUGINS.md says how) and ship a
firmware; until then catalog plugins install as unverified. Never commit a `.pem`.

Then give GitHub the key once, under **Settings → Environments → New environment** in this
repository:

1. Name it `catalog`.
2. Under **Required reviewers**, add yourself. Every catalog release then waits for your approval
   before the key is used.
3. Under **Deployment branches and tags**, choose **Selected branches and tags** and add the
   branch rule `main`, so no other branch or pull request can use it.
4. Under **Environment secrets**, add `CLAWPAL_PLUGIN_KEY` with the full contents of
   `clawpal-plugin-catalog.pem`, including the BEGIN and END lines.

And once, under **Settings**:

- **Actions → General → Workflow permissions**: leave the default read-only token. The publish
  job asks for `contents: write` itself, and only it.
- **Branches**: protect `main` (pull requests only, the `Check plugins` checks required, review
  from code owners required: [`.github/CODEOWNERS`](.github/CODEOWNERS) names you).
- **Security → Private vulnerability reporting**: on, so a malicious plugin can be reported
  privately.

Keep the key only in that secret and your offline backups. Anyone who controls your GitHub
account can approve a release, so protect it with a security key or an authenticator app. To
check a published catalog yourself: `python tools/catalog.py verify <folder with the release's
files> --public-key clawpal-plugin-catalog.pub.pem`.

## Licence

The catalog's tools and documents: MIT ([LICENSE](LICENSE)). Each plugin has its own open-source
licence in its folder.
