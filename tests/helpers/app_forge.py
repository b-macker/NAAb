#!/usr/bin/env python3
"""Changes an app made by `naab-lang build` and repairs its checksums.

    app_forge.py IN OUT CHANGE [ARG...]

What someone who has the file can do: everything but sign. The mark's SHA-256,
and the SHA-256 and size of a changed file on the contents page, are always put
right, so an app that refuses the result does so for its signature. The layout is
the one src/runtime/app_image.cpp describes.

    same                    nothing: the result must run, or this tool is broken
    file NAME TEXT          one of its files holds TEXT
    data NAME TEXT          the same for one of the files its program reads
    data-only NAME TEXT     ... and the page, which the signature covers, is left as it was
    page KEY JSON           one entry of the contents page: "program", "rules", ...
    engine                  one byte of the NAAb part, and the page made to agree
    engine-only             the same, the page left alone
    unsign                  the signature taken out
    resign KEY.pem          signed again, with another key (needs openssl)
    from APP                the page and files of IN with the signature of APP
    age KEY.pem DAYS        signed again as of DAYS ago
    plain KEY.pem           signed again over the page alone, as govern.json is
    print page|signature|key|blank-sha256
"""
import base64
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import time

TAG = b"NAAb-app-" + b"mark\x01\xf7\x0a"
SIGNED_AS = b"The contents page of a NAAb app\n"


def read(path):
    raw = open(path, "rb").read()
    at = raw.find(TAG)
    offset, size = struct.unpack_from("<QQ", raw, at + 16)
    if at < 0 or offset + size != len(raw):
        sys.exit("app_forge.py: %s is not an app" % path)
    data, pos = raw[offset:], 0

    def block():
        nonlocal pos
        n, = struct.unpack_from("<Q", data, pos)
        pos += 8 + n
        return data[pos - n:pos]
    page, seal = block(), block()
    held = {"files": {}, "data": {}}
    for kind in held:
        for f in json.loads(page).get(kind, []):
            held[kind][f["name"]] = data[pos:pos + f["size"]]
            pos += f["size"]
    return {"engine": raw[:offset], "at": at, "page": json.loads(page), "raw_page": page, "seal": seal, **held}


def blanked(app):
    e, at = app["engine"], app["at"]
    return e[:at + 16] + bytes(48) + e[at + 64:]


def page_bytes(app):
    return json.dumps(app["page"], sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()


def write(app, path):
    page = app["raw_page"] if app["raw_page"] is not None else page_bytes(app)
    data = b"".join(struct.pack("<Q", len(b)) + b for b in (page, app["seal"]))
    data += b"".join(app[kind][f["name"]] for kind in ("files", "data") for f in json.loads(page).get(kind, []))
    e, at = app["engine"], app["at"]
    mark = struct.pack("<QQ", len(e), len(data)) + hashlib.sha256(data).digest()
    with open(path, "wb") as f:
        f.write(e[:at + 16] + mark + e[at + 64:] + data)
    os.chmod(path, 0o755)


def openssl_sign(text, key):
    with tempfile.TemporaryDirectory() as d:
        open(d + "/t", "wb").write(text)
        subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", key, "-rawin", "-in", d + "/t", "-out", d + "/s"],
                       check=True, capture_output=True)
        return base64.b64encode(open(d + "/s", "rb").read()).decode()


def sign(app, key, when, prefix=SIGNED_AS):
    page = app["raw_page"] if app["raw_page"] is not None else page_bytes(app)
    public = subprocess.run(["openssl", "pkey", "-in", key, "-pubout"], check=True, capture_output=True).stdout.decode()
    public = public.replace("\r", "")
    text = openssl_sign(prefix + page + b":" + str(when).encode(), key)
    app["seal"] = json.dumps({"key": public, "signature": "ed25519:%s:%d" % (text, when)}).encode()


def main():
    src, out, change, args = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
    app = read(src)
    if change in ("file", "data"):
        kind = {"file": "files", "data": "data"}[change]
        app[kind][args[0]] = args[1].encode()
        for f in app["page"][kind]:
            if f["name"] == args[0]:
                f["size"], f["sha256"] = len(args[1].encode()), hashlib.sha256(args[1].encode()).hexdigest()
        app["raw_page"] = None
    elif change == "data-only":
        app["data"][args[0]] = args[1].encode()
    elif change == "page":
        app["page"][args[0]] = json.loads(args[1])
        app["raw_page"] = None
    elif change in ("engine", "engine-only"):
        # In the ELF header's padding, and a part of the Windows header that only
        # DOS read: the program still runs.
        app["engine"] = app["engine"][:9] + b"\x01" + app["engine"][10:]
        if change == "engine":
            app["page"]["naab_sha256"] = hashlib.sha256(blanked(app)).hexdigest()
            app["raw_page"] = None
    elif change == "unsign":
        app["seal"] = b""
    elif change == "resign":
        sign(app, args[0], int(time.time()))
    elif change == "from":
        app["seal"] = read(args[0])["seal"]
    elif change == "age":
        sign(app, args[0], int(time.time()) - 86400 * int(args[1]))
    elif change == "plain":
        sign(app, args[0], int(time.time()), b"")
    elif change == "print":
        seal = json.loads(app["seal"] or b"{}")
        what = {"page": app["raw_page"], "signature": seal.get("signature", "").encode(),
                "key": seal.get("key", "").encode(), "blank-sha256": hashlib.sha256(blanked(app)).hexdigest().encode()}
        sys.stdout.buffer.write(what[args[0]])
        return
    elif change != "same":
        sys.exit(__doc__)
    write(app, out)


main()
