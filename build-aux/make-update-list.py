"""Makes the signed update list that installed copies of Castcloak read.

usage: make-update-list.py <setup.exe> <download url> <notes.json> <private key> <update.json>
notes.json: {"en-US": "...", "ko-KR": "..."}
Publish the setup file first and update.json last.
"""
import base64, hashlib, json, pathlib, re, subprocess, sys, tempfile

setup, url, notes, key, out = sys.argv[1:]
root = pathlib.Path(__file__).parents[1]
cmake = (root / "frontend/CMakeLists.txt").read_text()
data = pathlib.Path(setup).read_bytes()
payload = json.dumps({
    "build": int(re.search(r"CASTCLOAK_BUILD (\d+)", cmake)[1]),
    "version": re.search(r'CASTCLOAK_VERSION "(.+?)"', cmake)[1],
    "url": url,
    "sha256": hashlib.sha256(data).hexdigest(),
    "size": len(data),
    "notes": json.loads(pathlib.Path(notes).read_text(encoding="utf-8")),
}, ensure_ascii=False, indent=1).encode()

with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    (tmp / "payload").write_bytes(payload)
    subprocess.run(["openssl", "dgst", "-sha512", "-sign", key, "-out", tmp / "sig", tmp / "payload"], check=True)
    # Catches the wrong key here instead of on the PC of every user.
    app = (root / "frontend/utility/UpdateThread.cpp").read_text(encoding="utf-8")
    (tmp / "pub").write_text(re.search(r"-----BEGIN PUBLIC KEY-----.+?-----END PUBLIC KEY-----\n", app, re.S)[0])
    subprocess.run(["openssl", "dgst", "-sha512", "-verify", tmp / "pub", "-signature", tmp / "sig", tmp / "payload"], check=True)
    signature = (tmp / "sig").read_bytes()

pathlib.Path(out).write_text(json.dumps({"payload": base64.b64encode(payload).decode(), "signature": base64.b64encode(signature).decode()}))
print(payload.decode())
