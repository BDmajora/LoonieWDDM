#!/usr/bin/env python3
# Print the bug check of 64-bit Windows dumps, the driver list hits and stack values that point into them
import struct,sys
for p in sys.argv[1:]:
    d=open(p,'rb').read(0x2000); print(p.split('/')[-1],d[:8],'code %x'%struct.unpack_from('<I',d,0x38)[0],['%x'%x for x in struct.unpack_from('<4Q',d,0x40)],'type',struct.unpack_from('<I',d,0xf98)[0])
