from hashlib import sha256
import struct

def verify_package(path):
    data = path.read_bytes()
    magic, count, length, _ = struct.unpack_from("<4sIII", data)
    if magic != b"PFS0" or count != 3:
        raise ValueError("Expected a three-archive package")
    names = 16 + 24 * count
    body = names + length
    end = 0
    for i in range(count):
        offset, size, index, _ = struct.unpack_from("<QQII", data, 16 + 24 * i)
        start = names + index
        name = data[start:data.index(0, start, body)].decode("ascii")
        if offset != end or size == 0 or not name.endswith(".nca"):
            raise ValueError("Invalid package entry")
        end = offset + size
        digest = sha256(memoryview(data)[body + offset:body + end]).hexdigest()
        if name[:32] != digest[:32]:
            raise ValueError(f"Checksum mismatch for {name}")
    if body + end != len(data):
        raise ValueError("Package size mismatch")
    print("NSP SHA-256", sha256(data).hexdigest())
