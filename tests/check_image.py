"""Check the packaged ESP32 images emitted by an ESP-IDF lab build."""
import argparse
import hashlib
import struct
from pathlib import Path

VERSIONS = {"stable": "1.0.0", "candidate": "2.0.0-candidate", "faulty": "2.0.0-faulty"}
ENTRY = struct.Struct("<HBBII16sI")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def cstring(data):
    return data.split(b"\0", 1)[0].decode("ascii")


def check(folder, variant):
    app = (folder / "ota_lab.bin").read_bytes()
    merged = (folder / "merged-binary.bin").read_bytes()
    require(len(app) >= 112 and app[0] == 0xE9, "missing application header")
    require(app[23] == 1 and hashlib.sha256(app[:-32]).digest() == app[-32:], "bad image digest")
    require(int.from_bytes(app[32:36], "little") == 0xABCD5432, "bad application descriptor")
    require(cstring(app[48:80]) == VERSIONS[variant], "unexpected firmware version")
    require(cstring(app[80:112]) == "ota_lab", "unexpected project name")

    slots = {}
    table = merged[0x8000:0x9000]
    previous_end = 0x9000
    for index, entry in enumerate(ENTRY.iter_unpack(table)):
        magic, kind, subtype, start, size, label, _ = entry
        if magic == 0xEBEB:
            pos = index * ENTRY.size
            require(hashlib.md5(table[:pos]).digest() == table[pos+16:pos+32], "partition MD5 mismatch")
            break
        require(magic == 0x50AA, "unexpected partition record")
        name = cstring(label)
        require(name not in slots and size > 0, "duplicate or empty partition")
        require(previous_end <= start and start+size <= 4*1024*1024, "partition overlap or overflow")
        slots[name] = (kind, subtype, start, size)
        previous_end = start+size
    else:
        raise ValueError("missing partition table checksum")

    require(slots["otadata"][:2] == (1, 0) and slots["otadata"][3] == 8192, "invalid OTA state sectors")
    for name, expected in (("factory", 0), ("ota_0", 16), ("ota_1", 17)):
        kind, subtype, start, size = slots[name]
        require((kind, subtype) == (0, expected) and start % 65536 == 0, f"invalid {name} slot")
        require(len(app) <= size, f"application too large for {name}")
    factory = slots["factory"][2]
    require(merged[factory:factory+len(app)] == app, "factory image differs from OTA binary")
    print(f"PASS: {variant}, {len(app)} bytes, image digest, partition layout and factory payload")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("variant", choices=VERSIONS)
    args = parser.parse_args()
    check(args.folder, args.variant)
