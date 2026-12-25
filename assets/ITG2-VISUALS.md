# ITG2 visual and gameplay-data migration

These legacy assets were supplied by the repository owner. They are separate from the stock OpenITG game assets. The Pages builder merges this directory into the production library, without replacing existing stock files. Third-party asset rights are separate from the OpenITG source-code license.

* The repository's `Songs/` folders preserve the legacy stepcharts, timing, artwork and original music filenames. No source audio recording is included by this import. OpenITG ignores charts lacking their music; they will become selectable when their matching authorized audio is present.
* 194 video assets were checked with FFprobe for video-only streams and compressed where useful. Original names and legacy MPEG/AVI containers are retained to preserve references. Embedded audio is not included.
* Compatible visual themes and additional noteskins are included. Stock skin names stay untouched; overlapping dance skins are imported as `itg2-*`. Incomplete fallback theme data is retained under `LegacyThemeData/`, outside the selectable theme directory.
* Legacy binary Lua, executables, private keys, machine settings, caches, audio files and now-inapplicable sound redirects are excluded. The known-compatible stock fallback provides menu behavior and existing effects. Some old platform-specific theme actors may need additional repairs.
* The Pages runtime serves content-addressed 1 MiB chunks on demand; the assets are not fetched wholesale at startup.

The original private library is not part of this repository.
