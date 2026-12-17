#!/usr/bin/env python3
"""The coverage record's key for a ROM: the first 16 hex digits of the
SHA-1 of its bytes (a copier header left out), printed only when the
cartridge is one the coverage explorer and t1gen take, plain LoROM without
a coprocessor (map mode $x0 at $FFD5, chip byte at most $02, as t1gen
checks); else nothing. Used by n64/Makefile to make Tier 1's record
itself when T1COV is not given."""
import hashlib, sys

def main():
    data = open(sys.argv[1], 'rb').read()
    data = data[len(data) % 1024:]
    if len(data) < 0x8000:
        return
    mode, chips = data[0x7FD5], data[0x7FD6]
    if (mode & 0x0F) != 0 or chips > 0x02:
        return
    print(hashlib.sha1(data).hexdigest()[:16])

if __name__ == '__main__':
    main()
