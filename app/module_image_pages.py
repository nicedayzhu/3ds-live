"""Get the module image and main stack commitment from its NCCH exheader."""
import struct
import sys
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
if data[0x100:0x104] != b"NCCH" or len(data) < 0x600:
    raise SystemExit("Invalid module NCCH")
header = data[0x200:0x240]
def word(offset):
    return struct.unpack_from("<I", header, offset)[0]

def pages(n):
    return (n + 4095) // 4096

count = word(0x14) + word(0x24) + max(word(0x34), pages(word(0x38) + word(0x3c))) + pages(word(0x1c))
print(f"#define SMALL_IMAGE_BYTES {count * 4096}u")
