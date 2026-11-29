"""The catalog's checks and release steps. CI runs these; they run the same way on a PC.

    python tools/catalog.py changed --base origin/main          ids whose folder changed (JSON)
    python tools/catalog.py check [ids] [--base origin/main]   manifest, files, licence, domains, version
    python tools/catalog.py build [ids] --sdk <SDK>            build with the SDK, check size and API
    python tools/catalog.py report [ids] --sdk <SDK>           what each package imports, as Markdown
    python tools/catalog.py host-tests [ids]                   run plugins/<id>/tests/host_test.c on this PC
    python tools/catalog.py release --packages <dir> --key <pem> --out <dir> [--previous <dir>]
                                                              sign built packages, write and sign index.json
    python tools/catalog.py verify <dir> --public-key <pem>    check a published catalog

With no ids, every plugin in plugins/. <SDK> is a checkout of ClawPal's main repository (the SDK
is plugins/sdk there) or an unpacked SDK zip; CI takes it from the ref in sdk.json. Python 3.10+;
`release` and `verify` need the `cryptography` package (ESP-IDF's Python has it).
"""
import argparse
import datetime
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[1]
PLUGINS = REPO / "plugins"
SLOT_PACKAGE_MAX = 258048
# Open-source licences a plugin may use (SPDX ids). Ask in an issue to add another OSI-approved one.
LICENSES = {"MIT", "Apache-2.0", "BSD-2-Clause", "BSD-3-Clause", "ISC", "Zlib", "MPL-2.0", "LGPL-2.1-or-later",
            "LGPL-3.0-or-later", "GPL-2.0-or-later", "GPL-3.0-or-later", "Unlicense", "0BSD"}
PERMISSIONS = {
    "network": "fetches from the internet over the display's Wi-Fi (cp_http_get)",
    "storage": "keeps values on the display (cp_store_*)",
    "settings": "has settings on the PC app's Plugins page",
    "autoload": "may open itself (wants_screen)",
}
# What may sit in a plugin's folder: source, text and pictures. Never a compiled file.
ALLOWED = {".c", ".h", ".json", ".md", ".png", ".py", ".txt"}
ALLOWED_NAMES = {"LICENSE", "LICENSE.md", "LICENSE.txt", "NOTICE"}
URL = re.compile(r"\b(?:https?|wss?)://([A-Za-z0-9.-]+)")


class Problems(list):
    def need(self, ok, message):
        if not ok:
            self.append(message)
        return ok


# ---- Finding things ---------------------------------------------------------------------------

def plugin_ids(ids):
    every = sorted(p.name for p in PLUGINS.iterdir() if (p / "plugin.json").is_file())
    for pid in ids or []:
        if pid not in every:
            sys.exit(f"no plugin {pid} in plugins/")
    return list(ids) if ids else every


def spec_of(pid):
    return json.loads((PLUGINS / pid / "plugin.json").read_text(encoding="utf-8-sig"))


def load_sdk(path):
    """plugin.py from a ClawPal checkout (plugins/sdk, or scripts/ on older trees) or an SDK zip."""
    root = pathlib.Path(path).resolve()
    for candidate in (root / "plugins" / "sdk" / "plugin.py", root / "plugin.py", root / "sdk" / "plugin.py", root / "scripts" / "plugin.py"):
        if candidate.is_file():
            spec = importlib.util.spec_from_file_location("clawpal_plugin_sdk", candidate)
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
            return module
    sys.exit(f"{root} has no ClawPal plugin SDK (plugins/sdk/plugin.py): check the ref in sdk.json")


def git(*args):
    return subprocess.run(["git", *args], cwd=REPO, capture_output=True, text=True, check=True).stdout


def version_key(version):
    """1.10.0 > 1.9.2; a pre-release (1.0.0-beta) sorts before its release."""
    main, _, pre = version.partition("-")
    parts = [int(p) if p.isdigit() else 0 for p in re.split(r"[.+]", main)]
    return parts + [0] * (4 - len(parts)), 0 if pre else 1, pre


# ---- changed ----------------------------------------------------------------------------------

def changed(base):
    files = git("diff", "--name-only", f"{base}...HEAD").split()
    shared = any(f.startswith(("tools/", ".github/workflows/")) or f == "sdk.json" for f in files)
    ids = sorted({f.split("/")[1] for f in files if f.startswith("plugins/") and f.count("/") >= 2})
    ids = [i for i in ids if (PLUGINS / i / "plugin.json").is_file()]
    return plugin_ids(None) if shared else ids


# ---- check ------------------------------------------------------------------------------------

def check_plugin(pid, base=None):
    """The review rules a machine can check (CONTRIBUTING.md has the rest)."""
    p = Problems()
    folder = PLUGINS / pid
    try:
        spec = spec_of(pid)
    except ValueError as error:
        return [f"plugin.json is not valid JSON: {error}"]
    p.need(spec.get("id") == pid, f"the folder is plugins/{pid} but the id is {spec.get('id')!r}: they must match")
    p.need(re.match(r"^[a-z][a-z0-9_]{1,12}$", str(spec.get("id", ""))), "id: 2 to 13 of a-z 0-9 _, starting with a letter")
    for field in ("name", "version", "author", "license", "api"):
        p.need(isinstance(spec.get(field), str) and spec[field], f"plugin.json needs \"{field}\"")
    p.need(spec.get("license") in LICENSES, f"license: an open-source SPDX id, one of {', '.join(sorted(LICENSES))}")
    p.need(re.match(r"^\d+\.\d+$", str(spec.get("api", ""))), "api: the plugin API it's written for, \"major.minor\" (e.g. \"1.0\")")
    p.need(re.match(r"^\d+\.\d+\.\d+([-+][0-9A-Za-z.-]+)?$", str(spec.get("version", ""))), "version: major.minor.patch, e.g. 1.0.0")
    # Files: sources, docs and pictures only.
    for f in sorted(folder.rglob("*")):
        if not f.is_file() or {"build", "__pycache__"} & set(f.relative_to(folder).parts):
            continue
        rel = f.relative_to(folder).as_posix()
        p.need(f.suffix.lower() in ALLOWED or f.name in ALLOWED_NAMES, f"{rel}: only source, text and PNG files belong here (no binaries)")
        if f.suffix.lower() == ".png":
            p.need(f.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n", f"{rel}: not a PNG")
            p.need(f.stat().st_size <= 256 * 1024, f"{rel}: over 256 KB")
    for required in ("README.md", "icon.png"):
        p.need((folder / required).is_file(), f"{required} is missing")
    p.need(any((folder / n).is_file() for n in ("LICENSE", "LICENSE.md", "LICENSE.txt")), "LICENSE is missing")
    icon = folder / "icon.png"
    if icon.is_file():
        data = icon.read_bytes()
        w, h = int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")
        p.need(w == h and 32 <= w <= 256, f"icon.png: square, 32 to 256 pixels (it is {w} x {h})")
    sources = spec.get("sources", [])
    p.need(isinstance(sources, list) and sources, "sources: a list of .c files")
    for s in sources:
        p.need(isinstance(s, str) and s.endswith(".c") and (folder / s).is_file() and ".." not in s, f"sources: {s} is not a .c file in the folder")
    # Permissions and domains, checked against the source: every address it can reach is declared.
    permissions = spec.get("permissions", [])
    p.need(isinstance(permissions, list) and set(permissions) <= set(PERMISSIONS),
           f"permissions: a list of {', '.join(PERMISSIONS)}")
    domains = spec.get("domains", [])
    hosts = set()
    if p.need(isinstance(domains, list), "domains: a list of {\"host\", \"why\"}"):
        for d in domains:
            if p.need(isinstance(d, dict) and isinstance(d.get("host"), str) and isinstance(d.get("why"), str) and d["why"].strip(),
                      "domains: each one needs \"host\" and a \"why\" that users will read"):
                p.need(re.match(r"^[a-z0-9.-]+\.[a-z]{2,}$", d["host"]), f"domains: {d['host']} is not a host name")
                hosts.add(d["host"])
    text = "\n".join(f.read_text(encoding="utf-8", errors="replace") for f in folder.rglob("*.[ch]")
                     if "tests" not in f.relative_to(folder).parts and "simulator" not in f.relative_to(folder).parts)
    for host in sorted(set(URL.findall(text))):
        p.need(host in hosts, f"the source reaches {host}, which isn't in \"domains\"")
    p.need(("network" in permissions) == bool(hosts), "\"network\" permission and \"domains\" go together")
    p.need(bool(spec.get("settings")) == ("settings" in permissions), "\"settings\" permission and settings go together")
    p.need(bool(spec.get("autoload")) == ("autoload" in permissions), "\"autoload\" permission and \"autoload\": true go together")
    # An update must raise the version: the display and the catalog key everything on it.
    if base:
        try:
            old = json.loads(git("show", f"{base}:plugins/{pid}/plugin.json"))
        except subprocess.CalledProcessError:
            old = None
        touched = git("diff", "--name-only", f"{base}...HEAD", "--", f"plugins/{pid}").split()
        code = [f for f in touched if not f.startswith(f"plugins/{pid}/screenshots/") and not f.endswith(".md")]
        if old and code:
            p.need(version_key(str(spec.get("version", "0"))) > version_key(str(old.get("version", "0"))),
                   f"version: raise it above {old.get('version')} (this changes the plugin)")
    return p


# ---- build and report -------------------------------------------------------------------------

def build(pid, sdk, out):
    """Builds with the SDK's own tool (which checks every import against the API) and checks the
    package's size and API version."""
    p = Problems()
    spec = spec_of(pid)
    try:
        target = sdk.build(PLUGINS / pid)
    except SystemExit as error:
        return None, [f"build: {error}"]
    data = pathlib.Path(target).read_bytes()
    manifest, _, elf = sdk.unpack(data)
    manifest = json.loads(manifest)
    p.need(len(data) <= SLOT_PACKAGE_MAX, f"the package is {len(data)} bytes; a slot holds {SLOT_PACKAGE_MAX}")
    major, minor = (int(x) for x in manifest["api"].split("."))
    want_major, want_minor = (int(x) for x in spec["api"].split("."))
    p.need(major == want_major, f"api: plugin.json says {spec['api']} but the SDK is API {manifest['api']} (another major)")
    needed = max([sdk.exports().get(name, 0) for name in imported(sdk, elf)] or [0])
    p.need(needed <= want_minor, f"api: it calls functions from API 1.{needed}; say \"api\": \"{major}.{needed}\" in plugin.json")
    out.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(target, out / f"{pid}.clawpal-plugin")
    return out / f"{pid}.clawpal-plugin", p


def imported(sdk, elf_bytes):
    tmp = REPO / "build" / "imports.elf"
    tmp.parent.mkdir(exist_ok=True)
    tmp.write_bytes(elf_bytes)
    return sdk.imports(tmp)


CATEGORIES = [
    ("Network", lambda n: n == "cp_http_get"),
    ("Storage on the display", lambda n: n.startswith("cp_store_")),
    ("Opens itself", lambda n: n == "cp_open"),
    ("Clock", lambda n: n in ("cp_wall_clock", "time", "localtime_r", "gmtime_r", "strftime")),
    ("Wi-Fi and PC state", lambda n: n in ("cp_wifi_connected", "cp_pc_connected")),
    ("Random numbers", lambda n: n in ("cp_random", "lv_rand")),
    ("JSON", lambda n: n.startswith("cJSON_")),
    ("Memory", lambda n: n in ("malloc", "calloc", "realloc", "free", "lv_mem_alloc", "lv_mem_free")),
    ("Other ClawPal calls", lambda n: n.startswith("cp_")),
    ("LVGL", lambda n: n.startswith("lv_")),
    ("C library and compiler helpers", lambda n: True),
]


def report(pid, sdk, package):
    """What a reviewer wants first: what the plugin can do, from what it actually imports."""
    spec = spec_of(pid)
    manifest, signature, elf = sdk.unpack(package.read_bytes())
    names = imported(sdk, elf)
    groups = {title: [] for title, _ in CATEGORIES}
    for name in names:
        groups[next(title for title, test in CATEGORIES if test(name))].append(name)
    yes = lambda title: "**yes**" if groups[title] else "no"
    hosts = ", ".join(f"`{d['host']}`" for d in spec.get("domains", [])) or "none"
    lines = [
        f"### {spec['name']} {spec['version']} (`{pid}`)",
        "",
        f"Package {package.stat().st_size:,} bytes (a slot holds {SLOT_PACKAGE_MAX:,}), ELF {len(elf):,} bytes, "
        f"API {json.loads(manifest)['api']}, ELF SHA-256 `{hashlib.sha256(elf).hexdigest()}`",
        "",
        f"- network: {yes('Network')} (declared domains: {hosts})",
        f"- storage: {yes('Storage on the display')}",
        f"- opens itself: {'**yes**' if groups['Opens itself'] or spec.get('autoload') else 'no'}",
        f"- settings: {len(spec.get('settings', []))}",
        f"- declared permissions: {', '.join(spec.get('permissions', [])) or 'none'}",
        "",
        "<details><summary>Every imported function ({})</summary>".format(len(names)),
        "",
    ]
    for title, _ in CATEGORIES:
        if groups[title]:
            lines.append(f"- {title}: " + ", ".join(f"`{n}`" for n in groups[title]))
    lines += ["", "</details>", ""]
    # Imports that contradict the declared permissions are problems, not just facts.
    p = Problems()
    perms = set(spec.get("permissions", []))
    p.need(bool(groups["Network"]) == ("network" in perms), "network: what it imports and its \"network\" permission disagree")
    # Reading settings needs only cp_store_get; writing anything is storage.
    writes = {"cp_store_set", "cp_store_erase"} & set(names)
    p.need(not writes or "storage" in perms, "storage: it writes with cp_store_* without the \"storage\" permission")
    p.need(not groups["Opens itself"] or "autoload" in perms, "cp_open needs the \"autoload\" permission")
    return "\n".join(lines), p


# ---- host tests -------------------------------------------------------------------------------

def host_tests(pid):
    test = PLUGINS / pid / "tests" / "host_test.c"
    if not test.is_file():
        return None
    spec = spec_of(pid)
    # Every source except the one with the plugin's entry point (it needs the display).
    sources = [PLUGINS / pid / s for s in spec["sources"] if "CLAWPAL_PLUGIN(" not in (PLUGINS / pid / s).read_text(encoding="utf-8")]
    out = REPO / "build" / f"host_test_{pid}{'.exe' if os.name == 'nt' else ''}"
    out.parent.mkdir(exist_ok=True)
    cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("gcc")
    command = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
    includes = sorted({f"-I{s.parent}" for s in sources})
    result = subprocess.run([*command, "-O2", "-std=gnu17", *includes, str(test), *map(str, sources), "-lm", "-o", str(out)])
    if result.returncode:
        return False
    return subprocess.run([str(out)]).returncode == 0


# ---- release: sign, index, sign the index ------------------------------------------------------

def key_id(public_key):
    from cryptography.hazmat.primitives import serialization
    point = public_key.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    return hashlib.sha256(point).hexdigest()[:16]


def raw_signature(private_key, data):
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    r, s = utils.decode_dss_signature(private_key.sign(data, ec.ECDSA(hashes.SHA256())))
    return r.to_bytes(32, "big") + s.to_bytes(32, "big")


def check_raw_signature(public_key, signature, data):
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    if len(signature) != 64:
        return False
    der = utils.encode_dss_signature(int.from_bytes(signature[:32], "big"), int.from_bytes(signature[32:], "big"))
    try:
        public_key.verify(der, data, ec.ECDSA(hashes.SHA256()))
        return True
    except InvalidSignature:
        return False


def revocations():
    data = json.loads((REPO / "revoked.json").read_text(encoding="utf-8"))
    p = Problems()
    p.need(data.get("format") == 1 and isinstance(data.get("revoked"), list), "revoked.json: {\"format\": 1, \"revoked\": [...]}")
    for n, r in enumerate(data.get("revoked", [])):
        p.need(all(isinstance(r.get(k), str) and r[k] for k in ("id", "version", "elf_sha256", "reason", "date")),
               f"revoked.json[{n}]: id, version, elf_sha256, reason and date")
        p.need(re.match(r"^[0-9a-f]{64}$", str(r.get("elf_sha256", ""))), f"revoked.json[{n}].elf_sha256: 64 hex digits")
        p.need(re.match(r"^\d{4}-\d\d-\d\d$", str(r.get("date", ""))), f"revoked.json[{n}].date: YYYY-MM-DD")
    if p:
        sys.exit("\n".join(p))
    return data["revoked"]


# The package format (ClawPal's docs/PLUGINS.md, "The package"): magic, three lengths, the
# manifest (JSON), the catalog signature (0 or 64 bytes) and the ELF. The signature is ECDSA
# P-256, raw r || s, over the SHA-256 of the manifest's bytes; the manifest names the ELF's hash.
MAGIC = b"CLAWPLG1"


def unpack(data):
    if data[:8] != MAGIC or len(data) < 20:
        raise ValueError("not a ClawPal plugin package")
    m, s, e = (int.from_bytes(data[i:i + 4], "little") for i in (8, 12, 16))
    if 20 + m + s + e != len(data):
        raise ValueError("the package's lengths don't add up")
    return data[20:20 + m], data[20 + m:20 + m + s], data[20 + m + s:]


def pack(manifest, signature, elf):
    return MAGIC + b"".join(len(x).to_bytes(4, "little") for x in (manifest, signature, elf)) + manifest + signature + elf


def release(packages, key_path, out, previous_dir=None, base_url=""):
    """Signs the packages CI built (one <id>.clawpal-plugin per plugin in `packages`) with the
    catalog key and writes the catalog into `out`: <id>-<version>.clawpal-plugin, <id>.png,
    index.json and index.json.sig (raw r || s, ECDSA P-256 over the SHA-256 of index.json's
    bytes). It runs no plugin code and needs no compiler: the job holding the key does only this.

    `previous_dir` holds the published index.json and its packages. A version that's already
    published must have the same ELF (a changed plugin needs a new version; and the build is
    reproducible); its signed package is reused byte for byte, so its hash never changes."""
    from cryptography.hazmat.primitives import serialization
    key = serialization.load_pem_private_key(pathlib.Path(key_path).read_bytes(), password=None)
    previous_dir = pathlib.Path(previous_dir) if previous_dir else None
    old_index = previous_dir / "index.json" if previous_dir else None
    previous = json.loads(old_index.read_text(encoding="utf-8")) if old_index and old_index.is_file() else {"serial": 0, "plugins": []}
    published = {(p["id"], p["version"]): p for p in previous.get("plugins", [])}
    revoked = revocations()
    out.mkdir(parents=True, exist_ok=True)
    entries, problems = [], Problems()
    for pid in plugin_ids(None):
        spec = spec_of(pid)
        problems += [f"{pid}: {m}" for m in check_plugin(pid)]
        built = pathlib.Path(packages) / f"{pid}.clawpal-plugin"
        if not problems.need(built.is_file(), f"{pid}: no package was built ({built.name})"):
            continue
        manifest, _, elf = unpack(built.read_bytes())
        meta = json.loads(manifest)
        problems.need(meta["id"] == pid and meta["version"] == spec["version"], f"{pid}: the package is {meta['id']} {meta['version']}")
        elf_sha = hashlib.sha256(elf).hexdigest()
        if any(r["id"] == pid and (r["version"] == spec["version"] or r["elf_sha256"] == elf_sha) for r in revoked):
            print(f"{pid} {spec['version']} is revoked: left out of the index")
            continue
        name = f"{pid}-{spec['version']}.clawpal-plugin"
        old = published.get((pid, spec["version"]))
        if old:
            if not problems.need(old["elf_sha256"] == elf_sha,
                                 f"{pid} {spec['version']} is already published with another ELF ({old['elf_sha256'][:16]}): raise the version"):
                continue
            reuse = previous_dir / name
            if not problems.need(reuse.is_file() and hashlib.sha256(reuse.read_bytes()).hexdigest() == old["sha256"],
                                 f"{pid} {spec['version']}: put the published {name} next to the previous index.json"):
                continue
            shutil.copyfile(reuse, out / name)
        else:
            (out / name).write_bytes(pack(manifest, raw_signature(key, manifest), elf))
        data = (out / name).read_bytes()
        strings = spec.get("strings", {})
        entries.append({
            "id": pid, "name": spec["name"], "version": spec["version"], "author": spec.get("author", ""),
            "license": spec["license"], "api": meta["api"],
            "size": len(data), "sha256": hashlib.sha256(data).hexdigest(), "elf_sha256": elf_sha,
            "url": base_url + name, "icon": base_url + f"{pid}.png",
            "description": {lang: t["description"] for lang, t in strings.items() if "description" in t},
            "permissions": spec.get("permissions", []), "domains": spec.get("domains", []),
            "source": f"plugins/{pid}",
        })
        shutil.copyfile(PLUGINS / pid / "icon.png", out / f"{pid}.png")
    if problems:
        sys.exit("not released:\n  " + "\n  ".join(problems))
    index = {
        "format": 1,
        # Clients refuse an index whose serial is lower than one they've seen: an old, signed
        # index can't be replayed to hide a revocation.
        "serial": int(previous.get("serial", 0)) + 1,
        "generated": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "key": key_id(key.public_key()),
        "plugins": entries,
        "revoked": revoked,
    }
    text = (json.dumps(index, ensure_ascii=False, indent=1) + "\n").encode("utf-8")
    (out / "index.json").write_bytes(text)
    (out / "index.json.sig").write_bytes(raw_signature(key, text))
    print(f"index serial {index['serial']}: {len(entries)} plugins, {len(revoked)} revoked, key {index['key']}")


def verify(folder, public_key_path):
    """What a client does: the index's signature, then each package's hash and signature."""
    from cryptography.hazmat.primitives import serialization
    public = serialization.load_pem_public_key(pathlib.Path(public_key_path).read_bytes())
    folder = pathlib.Path(folder)
    text = (folder / "index.json").read_bytes()
    if not check_raw_signature(public, (folder / "index.json.sig").read_bytes(), text):
        sys.exit("index.json: the signature does not match this key")
    index = json.loads(text)
    for entry in index["plugins"]:
        data = (folder / pathlib.PurePosixPath(entry["url"]).name).read_bytes()
        if hashlib.sha256(data).hexdigest() != entry["sha256"] or len(data) != entry["size"]:
            sys.exit(f"{entry['id']}: the package doesn't match the index")
        # The display's own check: the signature over the manifest, which names the ELF's hash.
        try:
            manifest, signature, elf = unpack(data)
        except ValueError as error:
            sys.exit(f"{entry['id']}: {error}")
        if not check_raw_signature(public, signature, manifest):
            sys.exit(f"{entry['id']}: the package's catalog signature is missing or wrong")
        if not json.loads(manifest)["sha256"] == hashlib.sha256(elf).hexdigest() == entry["elf_sha256"]:
            sys.exit(f"{entry['id']}: the ELF's hash doesn't match")
    print(f"index serial {index['serial']} and {len(index['plugins'])} packages verified")


# ---- main -------------------------------------------------------------------------------------

def finish(results):
    failed = {pid: p for pid, p in results.items() if p}
    for pid, p in failed.items():
        print(f"{pid}:\n  " + "\n  ".join(p))
    if failed:
        sys.exit(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("changed"); p.add_argument("--base", required=True)
    p = sub.add_parser("check"); p.add_argument("ids", nargs="*"); p.add_argument("--base")
    for name in ("build", "report"):
        p = sub.add_parser(name); p.add_argument("ids", nargs="*"); p.add_argument("--sdk", required=True)
        p.add_argument("--out", default=str(REPO / "build" / "packages"))
    p = sub.add_parser("host-tests"); p.add_argument("ids", nargs="*")
    p = sub.add_parser("release"); p.add_argument("--packages", required=True); p.add_argument("--key", required=True)
    p.add_argument("--out", required=True); p.add_argument("--previous", help="a folder with the published index.json and packages")
    p.add_argument("--base-url", default="")
    p = sub.add_parser("verify"); p.add_argument("folder"); p.add_argument("--public-key", required=True)
    args = parser.parse_args()
    if args.command == "changed":
        print(json.dumps(changed(args.base)))
    elif args.command == "check":
        revocations()
        finish({pid: check_plugin(pid, args.base) for pid in plugin_ids(args.ids)})
        print("checks passed")
    elif args.command == "build":
        sdk = load_sdk(args.sdk)
        results = {}
        for pid in plugin_ids(args.ids):
            _, results[pid] = build(pid, sdk, pathlib.Path(args.out))
        finish(results)
    elif args.command == "report":
        sdk = load_sdk(args.sdk)
        results = {}
        for pid in plugin_ids(args.ids):
            package = pathlib.Path(args.out) / f"{pid}.clawpal-plugin"
            if not package.is_file():
                sys.exit(f"build {pid} first ({package} is missing)")
            text, results[pid] = report(pid, sdk, package)
            print(text)
        finish(results)
    elif args.command == "host-tests":
        results = {}
        for pid in plugin_ids(args.ids):
            ok = host_tests(pid)
            print(f"{pid}: {'no host tests' if ok is None else 'passed' if ok else 'FAILED'}")
            results[pid] = [] if ok is not False else ["host tests failed"]
        finish(results)
    elif args.command == "release":
        release(args.packages, args.key, pathlib.Path(args.out), args.previous, args.base_url)
    elif args.command == "verify":
        verify(args.folder, args.public_key)


if __name__ == "__main__":
    main()
