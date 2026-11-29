"""Checks the catalog's release and verify steps end to end with a throwaway key.

    python tests/test_catalog.py --sdk <ClawPal checkout or SDK zip>

It makes a P-256 key in a temporary folder (never the real catalog key, which lives only in the
`catalog` environment's secret), releases every plugin into another temporary folder, verifies
the result as a client would, then checks that tampering is caught: a changed index, a changed
package, another key, and a republished version with different code. Needs the plugin SDK's
compiler (as `catalog.py build`) and the `cryptography` package.
"""
import argparse
import json
import pathlib
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[1]
CATALOG = [sys.executable, str(REPO / "tools" / "catalog.py")]


def run(*args, ok=True):
    result = subprocess.run([*CATALOG, *args], capture_output=True, text=True)
    if (result.returncode == 0) != ok:
        sys.exit(f"catalog.py {' '.join(args)}: expected {'success' if ok else 'failure'}\n{result.stdout}\n{result.stderr}")
    return result.stdout + result.stderr


def make_key(folder, name):
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    key = ec.generate_private_key(ec.SECP256R1())
    private = folder / f"{name}.pem"
    public = folder / f"{name}.pub.pem"
    private.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    public.write_bytes(key.public_key().public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo))
    return private, public


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sdk", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        temp = pathlib.Path(temp)
        key, public = make_key(temp, "throwaway")
        _, other = make_key(temp, "other")
        # Build once (the toolchain job); release signs what was built (the job with the key).
        site, packages = temp / "site", temp / "packages"
        run("build", "--sdk", args.sdk, "--out", str(packages))
        print(run("release", "--packages", str(packages), "--key", str(key), "--out", str(site)).strip().splitlines()[-1])
        index = json.loads((site / "index.json").read_text(encoding="utf-8"))
        assert index["serial"] == 1 and index["plugins"], index
        print(run("verify", str(site), "--public-key", str(public)).strip())

        # Another key doesn't verify.
        run("verify", str(site), "--public-key", str(other), ok=False)
        # A changed index doesn't verify.
        original = (site / "index.json").read_bytes()
        (site / "index.json").write_bytes(original.replace(b'"serial": 1', b'"serial": 9'))
        run("verify", str(site), "--public-key", str(public), ok=False)
        (site / "index.json").write_bytes(original)
        # A changed package doesn't verify.
        package = site / pathlib.PurePosixPath(index["plugins"][0]["url"]).name
        data = bytearray(package.read_bytes())
        data[-10] ^= 0xFF
        saved = package.read_bytes()
        package.write_bytes(bytes(data))
        run("verify", str(site), "--public-key", str(public), ok=False)
        package.write_bytes(saved)

        # The next release counts the serial up and reuses the published package byte for byte.
        site2 = temp / "site2"
        run("release", "--packages", str(packages), "--key", str(key), "--out", str(site2), "--previous", str(site))
        index2 = json.loads((site2 / "index.json").read_text(encoding="utf-8"))
        assert index2["serial"] == 2 and index2["plugins"][0]["sha256"] == index["plugins"][0]["sha256"], index2
        run("verify", str(site2), "--public-key", str(public))
        # Without the published package next to the old index, it refuses rather than re-sign.
        (temp / "bare").mkdir()
        (temp / "bare" / "index.json").write_bytes((site / "index.json").read_bytes())
        run("release", "--packages", str(packages), "--key", str(key), "--out", str(temp / "site4"), "--previous", str(temp / "bare"), ok=False)
        # A published version whose code changed is refused.
        tampered = dict(index)
        tampered["plugins"] = [dict(p, elf_sha256="0" * 64) for p in index["plugins"]]
        (temp / "changed").mkdir()
        (temp / "changed" / "index.json").write_text(json.dumps(tampered), encoding="utf-8")
        out = run("release", "--packages", str(packages), "--key", str(key), "--out", str(temp / "site3"), "--previous", str(temp / "changed"), ok=False)
        assert "raise the version" in out, out
    print("catalog release checks passed")


if __name__ == "__main__":
    main()
