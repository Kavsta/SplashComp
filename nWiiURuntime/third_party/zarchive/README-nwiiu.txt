ZArchive (https://github.com/Exzap/ZArchive) by Exzap, vendored
from commit 965b66c8d67b6b7e30fd63b3b75aa91a99ff303b.

License: MIT No Attribution (MIT-0), see LICENSE. src/sha_256.[ch] is the
public-domain SHA-256 by amosnier (https://github.com/amosnier/sha-2).

Used for reading Wii U .wua archives (src/wua_vfs.cpp). The reader needs libzstd.
The runtime uses the reader and SHA-256 for its code cache. The tests use
the writer to generate synthetic archives.
Local reader changes validate section ranges, file tree structure, names and
block offsets, and fix the extended name length and large-read arithmetic.
The writer and SHA-256 implementation are unchanged.
