# ITG2 visual and gameplay-data migration

These legacy assets were supplied by the repository owner. They are separate from the stock OpenITG game assets. The Pages builder merges this directory into the production library, without replacing existing stock files. Third-party asset rights are separate from the OpenITG source-code license.

* The repository's `Songs/` folders preserve the legacy stepcharts, timing, artwork and original music filenames. No source audio recording is included by this import. OpenITG ignores charts lacking their music; they will become selectable when their matching authorized audio is present.
* 194 video assets were checked with FFprobe for video-only streams and compressed where useful. Original names and legacy MPEG/AVI containers are retained to preserve references. Embedded audio is not included.
* Compatible visual themes and additional noteskins are included. Stock skin names stay untouched; overlapping dance skins are imported as `itg2-*`. Incomplete fallback theme data is retained under `LegacyThemeData/`, outside the selectable theme directory.
* Legacy binary Lua, executables, private keys, machine settings, caches, audio files and now-inapplicable sound redirects are excluded. The known-compatible stock fallback provides menu behavior and existing effects. Some old platform-specific theme actors may need additional repairs.
* The Pages runtime serves content-addressed 1 MiB chunks on demand; the assets are not fetched wholesale at startup.

The original private library is not part of this repository.

## Browser theme compatibility

The original imported theme trees remain in the repository. During Pages packaging, unsupported generic headers and legacy script/metric overrides are preserved in `LegacyThemeData/` instead of shadowing native components. The ITG2 variants retain their supplied graphics, animations and palettes, with native menu/header fallbacks where their later actor API is incompatible. The PS2 theme uses the native title-menu scroller and evaluation layout because its original depends on arbitrary actor userdata fields and unsupported score actor APIs. The original PS2 animated backgrounds remain active, including their four-part effect timing (ramp/hold/ramp/hold) implemented in the native Actor binding. The rotating point arrays use a native per-frame visibility callback after the child actors have loaded, retaining their original spin and rear-angle visibility.

ITG1 Home uses a browser-compatible visual variant: its original blue grid backgrounds and matching native-size graphics are used with the OpenITG home menu behavior. Its complete original theme tree remains in `LegacyThemeData/itg1home/` in the packaged library, including the later PC-specific Lua, metrics and graphics. This is not a full port of the later PC-specific screen implementations.
