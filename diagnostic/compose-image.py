from hashlib import sha256
from pathlib import Path
from struct import unpack

factory = Path("../backups/dump-5lt2EX0C/factory-1.bin").read_bytes()
expected = "f29c3ab763c99bb2c4ad54885ec2dee96c28b0a2d90c0a78e1bab7ad35e41f83"
assert len(factory) == 65536 and sha256(factory).hexdigest() == expected
vectors = Path("vectors.bin").read_bytes()
text = Path("text.bin").read_bytes()
sp, *handlers = unpack("<48I", vectors)
assert sp == 0x20001800
assert all(handler & 1 and 0x0800fa00 <= handler - 1 < 0x0800fa00 + len(text)
           for handler in handlers)
assert 0 < len(text) <= 0x600 and factory[0xfa00:] == bytes([0xff]) * 0x600
candidate = bytearray(factory)
candidate[:len(vectors)] = vectors
candidate[0xfa00:0xfa00 + len(text)] = text
changed = [address for address in range(0, len(factory), 512)
           if factory[address:address + 512] != candidate[address:address + 512]]
assert all(offset == 0 or offset >= 0xfa00 for offset in changed)
print(f"Diagnostic text is {len(text)} bytes. Changed sectors: " +
      ", ".join(f"0x{0x08000000 + offset:08x}" for offset in changed))
Path("diagnostic.bin").write_bytes(candidate)
