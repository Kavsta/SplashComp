ZArchive (https://github.com/Exzap/ZArchive) by Exzap, vendored unmodified
from commit 965b66c8d67b6b7e30fd63b3b75aa91a99ff303b.

License: MIT No Attribution (MIT-0), see LICENSE. src/sha_256.[ch] is the
public-domain SHA-256 by amosnier (https://github.com/amosnier/sha-2).

Used for reading Wii U .wua archives (src/wua_vfs.cpp). The reader needs libzstd.
The writer (zarchivewriter.cpp) and sha_256.c are only built for the tests and
for the nwiiu_wua tool (pack/verify helpers); the game runtime links the reader.
Known upstream quirk (left as is): names longer than 127 bytes use a 2-byte
length whose high part is read from the wrong byte; Wii U paths never need it.
