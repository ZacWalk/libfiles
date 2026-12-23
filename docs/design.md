# libfiles design

libfiles reads media files - stills, camera raw, audio and video - for the applications that organize them: what a
file is, what its metadata says, and its pixels. It updates a file's metadata so that no interruption leaves the file
unreadable. It is C17, but for two fenced C++ adapters for camera raw, and follows dd's rules for
[memory](../../dd/docs/memory.md), [threads](../../dd/docs/threads.md), [C](../../dd/docs/c.md),
[building](../../dd/docs/build.md) and [testing](../../dd/docs/testing.md). This document holds what is particular to
libfiles: its parts, who owns its data, where its work runs, and the rules its formats keep.

## The parts

| Part | What it does |
| --- | --- |
| Base | The trap, scratch helpers, the windowed reader, the layouts drafts share, and the text, date and GPS rules |
| Identification | The format table, and the one identification every operation dispatches through |
| Still scan | A fixed record of what a still is, with a locator for each metadata part and thumbnail |
| Media scan | Audio and video: streams, duration, tags, the packet and cover art, without decoding |
| Metadata | EXIF, IPTC, ICC, ID3 and XMP: read, listed and written |
| Properties | What an organizer files by, reconciled across a file's blocks |
| Updates | A plan of source ranges replaced, a planner per format, and two ways to apply a plan |
| Decoding | Stills into the caller's memory, reduced while decoding where the codec can |
| HDR | HDR signals mapped to SDR, SDR edits carried back, and gain maps read and made |
| Encoding | Stills from the caller's pixels, lossless JPEG transforms, and JPEG to JPEG XL and back |
| Documents | Native documents - palettes, packed indices, frames, pages - read and written without flattening |
| Raw | Camera raw through LibRaw and the DNG SDK, behind two fenced C++ adapters |
| Codec glue | The codecs' allocators, inflate and Brotli for metadata, and a stub for each codec left out |

Reading and updating metadata needs no codec. The scans, the metadata blocks, properties and the writers parse their
containers themselves and include no codec header, so they work whichever codecs a build holds. libfiles' own inflate
(`zlib.c`) reads PNG's compressed text and profiles, compressed ID3 frames, Matroska's compressed codec headers and
QuickTime's compressed movie headers. JPEG XL's Brotli-compressed boxes are the exception: libjxl's Brotli reads them,
and a build without it (`brotli_none.c`) reads them only with the decompressor a caller gives in `lf_scan_limits`.

**The build.** One static library, `libfiles::libfiles` (`files.lib` on Windows, `libfiles.a` elsewhere), takes the
read side's sources from `CMakeLists.txt` and the pixels side's from `cmake/pixels_sources.cmake`. Two object libraries
join it:

- `libfiles_libexif`: libexif's presentation code - tag names, titles and descriptions, value text and maker-note
  decoders - which `tools/port_libexif.py` writes into `src/libexif_*.c`. Like a codec, it is built at its own warning
  level, apart from dd's.
- `libfiles_cxx`: the raw adapters, `raw_libraw.cpp` and `dng_xmp_sdk.cpp`, built as C++23 apart from the C. Each
  catches every exception at its C interface. They take LibRaw's and the DNG SDK's headers and definitions, not their
  link, since the DNG SDK links libfiles back for its XMP backend: a cycle CMake allows only among static libraries.

`cmake/pixels_sources.cmake` picks each codec's glue or its stub, `src/<codec>_none.c`, so no source asks the
preprocessor which codecs a build holds; a stub answers `DD_UNSUPPORTED`, or false to a capability question.
`version.h`, made from `cmake/version.h.in`, gives each codec's `LF_HAS_*` as 0 or 1 for a caller that must know at
compile time. `libfiles::png` is PNG encoding alone, a static library of its own (`encode_png.c` with the base and pixel
helpers it needs, linking libpng and zlib-ng privately): libfiles links it, and fast-draw and zpilot link it alone.
Every public header is compiled alone as C and as C++.

`LIBFILES_MEDIA`, off by default, adds the media libraries both Diffractor and ImageWalker 3.0 link directly:
`libfiles::ffmpeg`, `libfiles::openmpt`, `libfiles::bzip2` and `libfiles::lzma`. Their pins, source lists and
configuration have one owner here, in `cmake/media.cmake` and `cmake/media/`; `libfiles::libfiles` and
`libfiles::png` do not acquire a link to them. ImageWalker 1.0 and 2.x leave the option off. Media requires
`LIBFILES_PNG` and `LIBFILES_HEIF` for FFmpeg's zlib-ng and dav1d. Windows builds FFmpeg as a native static
CMake target with the checked-in x64/x86 configuration and NASM, without Bash, Make or WSL. Unix builds use
FFmpeg's configure and Make with the same format selection, plus the movie encoders used there.

## Data

libfiles follows dd's [memory rules](../../dd/docs/memory.md#the-rules): the caller gives every allocator and arena,
and no C source in `src` or `include` calls the C runtime's allocator, which the `alloc-sites` test checks.

**The scan record.** `lf_scan_record` is 1280 bytes of fixed-width numbers and text, with no pointer, so it can be
copied, kept and written to a cache as it is. Its text is `lf_short_text`: 64 bytes holding at most 63 of UTF-8, cut at
a character boundary and flagged when cut. Each part a scan locates has an `lf_locator` of 32 bytes: where its stored
bytes begin, how many the file stores, how many they come to, how they are stored, and over how many runs. `scan.c` and
`draft.c` assert these sizes, and those of the scan's packed block and of the records several blocks embed, so a change
to a layout is deliberate.

**Packed results.** A result with no fixed size is one block, packed through the caller's `dd_pack`
([packed blocks](../../dd/docs/memory.md#packed-blocks)). There are fourteen kinds, from `lf_scan_parts` and
`lf_properties_result` to `lf_xmp_text`, each with its own magic and version beside it in its header, since a block's
layout is part of its version. Each is drafted in scratch and packed by dd's `dd_pack_make`. The scan's, the media
scan's and the properties' blocks keep why a file could not be read whole as a 12-byte `lf_error_record`: a status, and
its words in the block.

**Instances.** `lf_decoder`, `lf_jpeg_encoder` and `lf_jpeg_transformer` are one block each
([instances](../../dd/docs/memory.md#instances-one-block)): `_size` and `_init` place one in the caller's block, aligned
to 8, and `_create` in a block from an allocator. `_close` gives back what the codec holds for one made by `_init`,
whose block stays the caller's, and `_destroy` closes one made by `_create` and frees its block. The decoder keeps
libjpeg's decompressor between images, and the encoder its compressor, because making one is not free. The encoder's
`_init` takes an allocator too, which each image's working memory grows through; the encoder and the transformer are
reset for each use, so a use that failed or stopped early does not fail the next. An `lf_xmp_meta` is made by
`lf_xmp_meta_create` from the caller's allocator; its nodes and strings grow through that allocator, and
`lf_xmp_meta_destroy` frees it whole.

**Arena-held state.** An `lf_write_plan` lives in the arena it is planned in, with its replacement data, until that
arena is freed or restored past it. An `lf_document_keeper` keeps a document's frames in an arena of the caller's,
which must outlive what it keeps and must not be the decode's scratch, since the decode restores that; past its
`maximum_retained_bytes`, 256 MiB by default, the decode answers `DD_LIMIT`.

**Codec memory.** libpng and libjxl allocate through the caller's allocator: `codec_memory.c` puts each block's start
and size before it, for a codec that frees without a size, and `jxl_runner.c` is libjxl's memory manager. Brotli
allocates from the scan's arena. libjpeg-turbo, libwebp, libheif, giflib, libtiff, LibRaw and the DNG SDK allocate for
themselves, and the glue gives that memory back through their own calls before the call returns, or at an instance's
close.

**The windowed reader** (`lf_file.h`) reads through the caller's `dd_file_reader` in blocks of `LF_FILE_BLOCK_SIZE`,
64 KiB, one read for each block touched, because a read over a network is a round trip. A failed read leaves a sticky
status - `DD_TRUNCATED`, `DD_IO`, `DD_TOO_LARGE` or the arena's refusal - rather than jumping out, so a parser checks
`lf_file_ok` after each structure and in every loop whose count the file gives.

**Codec errors that jump.** libjpeg's and libpng's fatal errors `longjmp` to a `setjmp` guarding the call in progress,
which answers a status with the codec's message; a refused allocation reaches libpng's error handler too. The PNG glue
keeps its state in the scratch arena, which libpng's callbacks reach through their error, io and memory pointers, so
what a `longjmp` leaves behind is read from memory the `longjmp` did not change.

## Threads

libfiles' own code makes no thread and keeps no state between calls: no C source holds a mutable static, a
thread-local or an atomic. Its free functions run on any number of threads at once. An instance - a decoder, a JPEG
encoder or transformer, an XMP packet - is used by one thread at a time; that holds for an XMP packet's queries too,
which keep a failure in its status. libfiles' own work spreads only over the caller's `dd_dispatch`
([where work runs](../../dd/docs/threads.md#where-work-runs)); libheif and libaom make threads of their own:

- **`lf_scan_folder`** scans on the dispatch, worker `w` in the arena `scratch.p[w]`, so the caller gives at least
  `dd_dispatch_width(dispatch)` arenas. The source's open and close are called from the workers at once and must be
  safe to be; close runs once for each open that succeeded, on the same worker. Progress is reported on the calling
  thread between batches. A stop gives the files not scanned, and the call, `DD_CANCELLED`. Without a dispatch it
  scans in order on the calling thread, in `scratch.p[0]`. A file that cannot be opened says why in its record.
- **libjxl** runs on the dispatch an `lf_decode_options`, `lf_jxl_options` or `lf_transcode_jpeg_to_jxl` gives, through
  `jxl_runner.c`, else on the calling thread.
- **libheif** decodes a grid's tiles on threads of its own, and libaom encodes on at most `lf_avif_options.threads`
  (0 for libheif's default, at most eight). libwebp is built without its threads.
- **The DNG SDK's XMP backend**, `dng_xmp_sdk.cpp`, holds the one process-wide state: the schemas the SDK registers,
  kept for the process's life and registered into each packet it makes, so every packet gives a schema the same
  prefix. They are written only while the SDK is set up, under its recursive lifecycle mutex, and read under
  `registry_mutex()`. The lifecycle mutex also serializes tear-down, which it refuses while a wrapper still holds
  metadata.

## The API's conventions

- **Nothing aborts for a file.** No call aborts for what a file holds, for a reader or codec that fails, or for a
  request it cannot meet: each returns a `dd_status` and fills the `dd_error` it is given, which may be null
  ([errors and checks](../../dd/docs/c.md#errors-and-checks)). Inside, `LF_CHECK` stops at `lf_trap` for a broken
  invariant alone, never for file content.
- **A scan describes a bad file.** `lf_scan`, `lf_scan_pack`, `lf_scan_media` and `lf_read_properties` give a
  malformed, short or unreadable file a result whose status and error say why; the call itself fails only when an
  arena or a pack refuses - `DD_TOO_SMALL`, with `pack->needed`, for a pack without an allocator - or an argument is
  wrong. A decode fails for the file with `DD_MALFORMED`, `DD_TRUNCATED` or `DD_UNSUPPORTED`, though one cut short
  may succeed as `truncated`.
- **What a failure writes.** `lf_scan` writes `*out` whole on `DD_OK` and leaves it untouched otherwise. A decode's
  outcome and `lf_plan_update`'s plan are written whatever the status.
- **Three result shapes** ([results](../../dd/docs/memory.md#results)): a fixed record; the caller's buffer, sized by
  a locator or by a first call that answers `DD_TOO_SMALL` with what it needs (`lf_read_part`, `lf_make_exif`,
  `lf_decode_into`); or one packed block through a `dd_pack`.
- **Scratch is restored** before a call returns. The scans, the properties calls and the calls on metadata blocks,
  such as `lf_make_exif`, `lf_read_iptc` and `lf_xmp_serialize`, require it; a packet read, an update, the decoders,
  the encoders and the raw and document decodes take a null scratch as an arena over their allocator. An arena
  refuses with `DD_NO_MEMORY` when it grows and `DD_LIMIT` when it is fixed; inside, `lf_arena_restore_keeping`
  restores scratch without losing a refusal.
- **Capabilities** are answered at run time by `lf_supports_file_type` and `lf_supports_image_format`, with a
  `_capability` form of each for one operation, by `lf_supports_encode_format`, and by an `lf_can_*` call for each
  single question (`lf_can_scan`, `lf_can_decode`, `lf_can_update`, `lf_can_decode_document`,
  `lf_can_encode_document`). `LF_HAS_*` answer at compile time.

## What each format is read and written as

`src/identify.c`'s `rows[]` is the one table of formats - each one's family, name, MIME type, extensions, and what
each operation does with it - and `lf_supports_file_type` and `lf_supports_image_format` answer from it.
`lf_can_decode` and `lf_can_decode_document` are in `identify.c` too, so identifying or scanning a file links no
decoder. `lf_scan`, `lf_scan_media`, `lf_read_packet` and `lf_plan_update` dispatch through the one identification, so
they never disagree about what a file is.

| Format | MIME type | Operations |
| --- | --- | --- |
| JPEG | `image/jpeg` | scan, decode, document, packet, update |
| PNG | `image/png` | scan, decode, document, packet, update |
| WebP | `image/webp` | scan, decode, packet, update |
| GIF | `image/gif` | scan, document, packet, update |
| Photoshop | `image/vnd.adobe.photoshop` | scan, decode, document, packet, update |
| BMP | `image/bmp` | scan, document |
| TIFF | `image/tiff` | scan, document, packet, update |
| HEIF and AVIF | `image/heif` | scan, decode, packet, update |
| JPEG XL | `image/jxl` | scan, decode, packet, update |
| PCX | `image/vnd.zbrush.pcx` | document |
| WordPerfect graphics | `image/x-wpg` | document |
| MP4 and QuickTime | `video/mp4` | media, packet, update |
| Matroska and WebM | `video/x-matroska` | media |
| AVI | `video/x-msvideo` | media, packet, update |
| WAV | `audio/wav` | media, packet, update |
| AIFF | `audio/aiff` | media, packet |
| ASF | `video/x-ms-asf` | media, packet, update |
| MPEG audio | `audio/mpeg` | media, packet, update |
| FLAC | `audio/flac` | media, packet |
| Ogg | `audio/ogg` | media |
| FLV | `video/x-flv` | media, packet, update |
| MPEG transport stream | `video/mp2t` | media |
| MPEG program stream | `video/mpeg` | media |

- **The operations**: scan is `lf_scan`, media `lf_scan_media`, decode `lf_decode`, document `lf_decode_document`,
  packet `lf_read_packet`, and update `lf_plan_update`.
- **Display precision**: 16-bit grayscale, RGB, Lab and CMYK Photoshop composites retain their source depth in the
  scan and round to 8-bit samples for display and document rows. The TIFF document reader also expands top-left
  unsigned grayscale and RGB strips with packed samples, 16-bit palette indices and double RGB to BGRA.
  Double RGB uses normalized levels unless the first strip contains a finite sample above one, in which case
  the page uses byte levels.
- **Codecs**: decode and document need the format's codec for JPEG, PNG, WebP, GIF, TIFF, HEIF and JPEG XL; Photoshop,
  BMP, PCX and WordPerfect graphics are read natively. `lf_supports_encode_format` says BMP always; JPEG, PNG, WebP,
  JPEG XL, GIF and TIFF with their codecs; AVIF with libheif; HEIC never.
- **Identification** needs `LF_IDENTIFY_BYTES`, 816: an MPEG transport stream is known only by its sync bytes, 188, 192
  or 204 apart, while sixteen bytes tell every other format. `lf_identify` reads a leading ID3v2 tag as MPEG audio;
  `lf_identify_file` looks past it, so a FLAC stream behind one is FLAC.
- **A low-overhead HEIF**, one with a `mini` box, is not read.
- **Camera raw has no signature.** `lf_scan_raw` and `lf_load_raw` take a `dd_file_reader` and the file's name, which
  LibRaw uses to find the companion file a few formats keep beside the raw one; libfiles never opens a path. A file
  LibRaw cannot read is a result with `success` 0, not a failure; without LibRaw both answer `DD_UNSUPPORTED`.

## The scan

The scan is the indexing path: it reads only the structure it needs, never image data, and gives a fixed record
(`lf_scan`) or the record with each part's bytes in one packed block (`lf_scan_pack`).

- **Options**: a zeroed `lf_scan_options` is the default. `LF_SCAN_INTENT_INDEX` is the cheapest read that still gives
  dimensions and metadata; `LF_SCAN_INTENT_INSPECT` adds the structure rows an inspector shows, for more reads.
- **Limits** (`lf_scan_limits_default`): 16 MiB of a JPEG's Photoshop resources, a resource that would cross it
  dropped whole; Brotli boxes of 16 MiB each and 32 MiB in all; 32 MiB of inflated media metadata in all and 16 MiB of
  one, what would pass it described rather than read.
- **Parts** (`lf_part`): EXIF, XMP, IPTC, ICC, Photoshop resources, the EXIF, TIFF and JFIF thumbnails, and a
  recording's cover art. A locator says how its part is stored (`lf_part_encoding`): a stored part is one run of the
  file's bytes, which `lf_read_part` reads into the caller's buffer; a deflated, Brotli-compressed, split or derived
  part comes from `lf_scan_pack`, which gives every part.
- **`lf_read_part` checks the file**: a part whose bytes the file does not hold where its scan found them is
  `DD_CHANGED`, and a buffer too small is `DD_TOO_SMALL` with the size, nothing written.
- **The record and the properties agree**: the record's properties come from the reconciliation `lf_read_properties`
  makes (`lf_properties_of_still`, `lf_properties_of_media`).

**Media** (`lf_scan_media`) reads headers and indexes, never media it does not need, and locates cover art rather
than reading it: one packed block of the container, its streams, duration, tags and packet. What a caller needs at
once - the duration, the first streams' facts, the tags' title, artist and album - `lf_scan` puts in its record. What
a media scan reads of a file's streams is what FFmpeg makes of them, which Diffractor's `files_2` suite holds it to.

## Properties

`lf_properties_result` is what an organizer files by - title, people, dates, rating, place, camera and the rest -
reconciled across a file's blocks by one rule, `lf_properties_overlay`: what a later block states replaces what earlier
ones gave, what it joins is added, its dates join theirs, and then created, digitized, modified and year settle on all
the dates. A still's blocks are read in the order EXIF (or a TIFF's own directories), IPTC, then the packet, the
orientation falling back to the scan's; a recording's container tags come first, then the packet.
`lf_read_properties` reads a file's blocks and reconciles them; `lf_read_properties_scanned` and
`lf_read_properties_media_scanned` reconcile a packed scan without reading the file again; each `lf_properties_from_*`
reads one block.

EXIF and IPTC state a property by holding text, a number or a date for it; XMP states one by holding it at all, so an
empty one clears what an earlier block said. A packet's property in another form than its schema gives reads as none,
and the rest of the packet still reads. `properties.c` reads by this table, and the writers follow it too:

| Property | XMP | EXIF | IPTC |
| --- | --- | --- | --- |
| title | `dc:title` | XPTitle | Object Name |
| description | `dc:description` | ImageDescription, else XPSubject | Caption |
| artist | `xmpDM:artist` | Artist, else XPAuthor | By-lines, joining the artist's names |
| creators | `dc:creator` | | |
| copyright | `dc:rights` | Copyright | Copyright Notice |
| copyright URL | `xmpRights:WebStatement` | | |
| keywords | `dc:subject`, even empty | XPKeywords, split at `;` | Keywords, joining earlier ones |
| rating | `xmp:Rating`, else `MicrosoftPhoto:Rating` | Rating or RatingPercent, the later | |
| label | `xmp:Label` | | |
| location | `exif:GPSLatitude` and `exif:GPSLongitude`, as a pair | the GPS directory, with altitude and speed | |
| city, state, country, credit, source | `photoshop:` of each name | | each dataset |
| album, album artist, genre, show, synopsis | `xmpDM:` of each name | | |
| track, disc, season, episode | `xmpDM:` of each name | | |
| comment | `xmpDM:logComment`, else `exif:UserComment` | UserComment, else XPComment | |
| raw file | `crs:RawFileName` | | |
| panorama | `GPano:ProjectionType`, or a panorama property alone | | |

- **Camera and exposure**: XMP's `tiff:Make`, `tiff:Model`, `tiff:Orientation`, `aux:Lens`, `exif:FNumber`,
  `exif:ExposureTime`, `exif:FocalLength` and `exif:FocalLengthIn35mmFilm`; EXIF's own tags, with its ISO, and its
  Software as the encoder.
- **Dates** are kept each with its tag. created is DateTimeOriginal, `exif:DateTimeOriginal`, IPTC's Date Created or
  `photoshop:DateCreated`, else the digitized date; digitized is DateTimeDigitized, `exif:DateTimeDigitized`, IPTC's
  Digital Creation Date or `xmp:CreateDate`; modified is DateTime, else `xmp:ModifyDate`. EXIF's dates take their
  offsets and fractions, and its GPS stamp is UTC. A date before 1800, or on 1 January 1970 or 1904, is a clock never
  set, and reads as none.
- **Rating** is stars from 1 to 5, 0 for none and -1 for rejected, as `xmp:Rating` has them. Windows keeps a percent
  beside them - EXIF's RatingPercent, ASF's `WM/SharedUserRating` and an MP4's Xtra box - which becomes stars by
  Windows' rule, `lf_stars_from_percent`, as does an EXIF Rating above 5; a negative Rating or RatingPercent reads as
  rejected. `MicrosoftPhoto:Rating`, read when `xmp:Rating` is absent, is a percent read in fifths, rounded up. An ID3
  POPM byte becomes stars by Windows Media Player's ranges (`lf_stars_from_popm`).
- **Keywords and by-lines**: IPTC's keywords join those before them, sorted, each once whatever its case, the first
  spelling kept; its by-lines join the artist's names after them, each once whatever its case, with `; ` between.
- **People and faces**: MWG regions (`mwg-rs:RegionList`) of type Face, scaled by their `AppliedToDimensions` where
  they give pixels; Microsoft's `MPRI:Regions` only when the packet has no MWG face; and `Iptc4xmpExt:PersonInImage`.
  Any of them states the property, even empty. A face is its name, perhaps empty, and its area as fractions of the
  stored picture from its top left; the people are the faces' non-empty names, then PersonInImage's, each once
  whatever its case.

## What an update keeps outside the packet

`lf_metadata_update` carries the packet, which a null leaves as it is, an optional Brotli decompressor, and
`lf_legacy_edits`, the fields a format keeps beside its packet: a field that is set replaces what the file holds, an
empty text or list removes it, and a field not set is left as it is.
`lft_check_round_trip` (`tests/lf_test_support.h`) writes every field to each writable format, by a patch and by a
rewrite, and requires exactly that format's set back:

- **JPEG, TIFF and Photoshop**: title, description, comment, creators, copyright, keywords, rating, taken, digitized,
  year, location, orientation, city, state, country, credit and source. The title goes to EXIF and IPTC both, the
  comment to Windows' XPComment too, and the place to IPTC alone.
- **WebP, JPEG XL and HEIF that hold EXIF**: the same but city, state, country, credit and source. A JPEG XL's
  orientation goes into its codestream, and its EXIF is made to agree, but one made from a JPEG is turned only where
  its EXIF takes the turn, so the JPEG it gives back stays true. In a HEIF, the rotations and mirrors of the primary
  image, its thumbnails and auxiliary images (Apple's gain map among them) and an ISO gain map are set to what the turn
  makes them, and the EXIF's orientation is made the primary's.
- **PNG, GIF and FLV, and a WebP, JPEG XL or HEIF without EXIF**: nothing; they do not gain EXIF.
- **MPEG audio**: title, artist, album, album artist, genre, comment, copyright, track, disc, rating and year, in ID3.
  An ID3v2.4 tag keeps the recorded date too; v2.3 keeps the time of day only to the minute, so a time with seconds
  does not read back whole. An untagged file gains an ID3v2.3 tag.
- **WAV**: title, artist, comment, copyright, genre, recorded and year, in its INFO list, and the title in DISP too. A
  Broadcast WAV keeps the same but recorded: its `bext` chunk is left as it is, so the edited date reads from the
  packet.
- **AVI**: title, artist, comment, copyright, genre, taken (IDIT, read over INFO's date) and year.
- **MP4 and QuickTime**: copyright (`cprt`), keywords and rating (Xtra), recorded (the movie header) and year. The
  iTunes atoms are not written.
- **ASF**: title, artist (as its author), comment (as its description), copyright, keywords, rating and recorded. The
  description stays in the packet alone.

## Writing safely

An update is planned, then applied. `lf_plan_update` reads the file's structure and gives an `lf_write_plan`: source
ranges replaced, sorted and never overlapping, everything between them kept. A file that cannot be updated gives a plan
whose error says why, and the call returns its status; an arena's refusal is `DD_NO_MEMORY` or `DD_LIMIT`. A packet
whose status is a failure is refused, so a packet that lost what the file held is never written over it.

The plan records the file it came from - its size, and an FNV-1a 64 digest of its first 4 KiB and of every range it
replaces - so applying it to any other file is `DD_CHANGED`, with nothing written. It is applied one of two ways:

- **Patched where it lies** (`lf_write_in_place`), when `lf_write_plan_patchable` says every replacement keeps its
  length but what is added at the very end. The additions are written and flushed first, as bytes nothing refers to;
  then the patches, a step at a time, lowest first, each flushed. It takes no memory.
- **Rewritten** (`lf_write_updated`) in one pass to a destination the caller has staged, cut to size and flushed where
  it can be; the source is never touched. Its buffer, up to 1 MiB and down to 4 KiB, is scratch. A source that proves
  shorter than planned is `DD_CHANGED`, and the partial destination is the caller's to discard.

Either way, every file an interruption could leave reads whole, with the old values or the new; `lft_interrupted_states`
and `lft_patch_states` check each state. For that, a writer never moves what it does not change:

- JPEG patches EXIF where it lies, or grows its segment at its end, so nothing in the EXIF block moves. A segment the
  file lacks goes after its leading APP0 and APP1, and every other segment keeps its place and bytes, but for a
  multi-picture index, whose sizes and offsets follow the pictures. Extended XMP segments are left as they are, and
  the main packet keeps the GUID that names them.
- `tiff_editor.c` edits IFD0 and the Exif and GPS directories without moving a byte the stream holds: maker notes keep
  the absolute offsets they rely on, and the thumbnail stays where IFD1 says. In a TIFF file, a packet that fits is
  written over the old one, and anything else is appended and pointed to; a DNG carries no IPTC.
- MP4 never changes chunk offsets. What fits is patched into the free space the movie's user data keeps; a box that
  does not is written whole at the end, made part of the file, and only then does the box it replaces become free.
- The packet is padded to the old packet's exact length when it fits there, so writing it is a patch, and is otherwise
  compact with the default padding (`lf_serialize_packet`, the writers' own).

## Decoding and HDR

A still decodes into the caller's memory one of two ways. `lf_decode_info` reads the frame from the header without a
pixel, and `lf_decode_into` fills a buffer of that frame, answering `DD_TOO_SMALL` with the frame it needs. Or
`lf_decode` and `lf_decoder_decode` ask an `lf_image_sink`:

- `accept` is asked first, by a decoder that learns the size only by decoding; `allocate` is called once, before any
  pixel, and the decoder writes every byte of each row's pixels and nothing past them, so a row's padding stays the
  caller's.
- `cancelled` is asked between rows by JPEG, PNG (an interlaced one once, before its passes) and Photoshop; WebP, HEIF
  and JPEG XL decode in one call and do not ask.
- `warning` is called as each is found. The outcome is written whatever the status; `DD_OK` may be `truncated`, with
  the rows the file did not reach cleared.

Start from `lf_decode_options_default`. A target size is reached while decoding where the codec can: JPEG's scaled
transform by 8, 4 or 2 (`lf_scale_denominator_for`), and WebP's scaler. HDR is mapped to SDR with 203 nits as white,
and the frame says `tone_mapped`; `keep_hdr` gives the signal instead, as RGBX16 or RGBA16, which `lf_map_hdr_to_sdr`
maps as a decode would. `hdr.h` also holds PQ and BT.2390's EETF, `lf_carry_sdr_edit` to carry an SDR edit back to an
HDR picture, `lf_make_gain_map`, ISO 21496-1 gain-map metadata written and read, and Apple's gain map in ISO terms.

**Encoding** writes stills from the caller's pixels. The document encoders - BMP, GIF, JPEG, PNG and TIFF - write
only once the whole file is made; the other encoders may leave a partial file on failure, for the caller to discard.
A `dd_memory_file` written into must not grow in that call's scratch. `lf_jpeg_encoder` and `lf_jpeg_transformer`,
which turns a JPEG losslessly, on its coefficients, are instances; the other encoders keep nothing.
`lf_transcode_jpeg_to_jxl` puts a JPEG into JPEG XL losslessly, and `lf_reconstruct_jpeg` gives the JPEG back.

## Codecs

Each codec is optional. It is fetched at its pin in `cmake/dd-dependencies.json` - by SHA-256, but skcms, which makes
no releases, by commit - and built by libfiles' own recipe, `cmake/<name>.cmake`, from upstream's tree unmodified
([dependencies](../../dd/docs/build.md#dependencies)). The configuration headers a codec's own build would generate are
in a folder of `cmake/` named for the codec.

| Option | Builds |
| --- | --- |
| `LIBFILES_JPEG` | libjpeg-turbo |
| `LIBFILES_PNG` | libpng, zlib-ng and `libfiles::png` |
| `LIBFILES_WEBP` | libwebp |
| `LIBFILES_HEIF` | libheif, with libde265 for HEIC decoding and dav1d for AVIF decoding |
| `LIBFILES_AVIF_ENCODE` | libaom and libheif's AV1 encoder plugin; requires `LIBFILES_HEIF` |
| `LIBFILES_JXL` | libjxl, with Highway, Brotli and skcms |
| `LIBFILES_RAW` | LibRaw, with the DNG SDK |
| `LIBFILES_GIF` | giflib |
| `LIBFILES_TIFF` | libtiff |
| `LIBFILES_BUILD_FUZZER` | the libFuzzer harness, `libfiles_fuzzer`; off by default |
| `LIBFILES_SANITIZE` | ASan over libfiles, the codecs and the tests, and fatal UBSan with GCC; off by default |

The codec options are on by default. Each codec is a target under `libfiles::` - aom, brotli, dav1d, de265, dng, gif,
heif, highway, jpeg, jxl, libpng, raw, skcms, tiff, webp and zlib - which a consumer may link too. Highway and
libjxl share `jxl.cmake`.

Set `LIBFILES_AVIF_ENCODE=OFF` to omit libaom without dropping AVIF and HEIC decoding or metadata editing.
`lf_supports_encode_format(LF_ENCODE_FORMAT_AVIF)` then returns false, and `lf_encode_avif` returns `DD_UNSUPPORTED`
without writing anything. `LIBFILES_HEIF=OFF` also disables AVIF encoding.

- **libheif** decodes with libjpeg, libde265, dav1d and its uncompressed codec, and encodes AVIF with libaom, built as
  an encoder alone, since dav1d decodes AV1. It builds no FFmpeg plugin: an application that wants one builds
  libheif's `plugins/decoder_ffmpeg.cc` and calls `heif_register_decoder_plugin`, which libheif keeps until
  `heif_deinit`.
- **libwebp** is one library, built without its threads, so a decode runs on the calling thread alone.
- **The DNG SDK** is built with `qDNGXMPFiles=0` and `qDNGXMPDocOps=0`, since its XMP backend has neither XMPFiles nor
  the toolkit's document operations. That backend is libfiles' `dng_xmp_sdk.cpp`, over libfiles' XMP, so the SDK needs
  no XMP Toolkit; the archive's own libjpeg, libjxl and toolkit are not built.

A codec chooses its SIMD by the architecture built for, which `cmake/arch.cmake` takes from the compiler under MSVC,
since `CMAKE_SYSTEM_PROCESSOR` names the host there, and from `CMAKE_SYSTEM_PROCESSOR` elsewhere. NASM
(`cmake/nasm.cmake`) is the consumer's when it has enabled `ASM_NASM`, else one on the path, else on Windows the pinned
release. Without NASM, libjpeg-turbo, dav1d and libaom build their C paths, as a codec does where the table names no
SIMD, and give the same pictures more slowly.

| Codec | SIMD |
| --- | --- |
| libjpeg-turbo | NASM on x86-64 and x86; Neon on ARM64 |
| zlib-ng | a source per instruction set, chosen at run time |
| libwebp | MSVC: SSE2, SSE4.1 and AVX2, or Neon on ARM64, chosen at run time; GCC and Clang: their baseline |
| skcms | baseline, AVX2 and AVX-512, chosen at run time |
| dav1d | NASM on x86-64 and x86; on ARM64, its assembly with GCC or Clang, chosen at run time, and C with MSVC |
| libaom | intrinsics and NASM on x86-64, chosen at run time; Neon on ARM64 |
| libde265 | SSE4.1 with MSVC on x86 and x64 |
| libpng | none: Intel's filters are opt-in and not enabled, and Neon is off |

## XMP

`lf_xmp_meta` behaves as Adobe's XMP Toolkit (XMPCore) does for the surface image and media applications use: the same
recovery from malformed packets, the same aliases, the same touch-ups of legacy forms, and the same rules for localized
text and arrays. Where the toolkit throws, a query or an edit is false, and the reason goes in the packet's status.

- **Parsing** takes UTF-8, UTF-16 or UTF-32, with or without a byte-order mark or packet wrapper; bytes that are not
  valid UTF-8 are read as Windows-1252. A malformed packet keeps what precedes its first fault, and text with no
  `rdf:RDF` leaves the packet empty. The parse is false only for a packet the toolkit rejects whole - an alias to
  x-default that carries its own language - which leaves the packet empty with a malformed status, so its emptiness is
  never mistaken for the file's.
- **The status** (`lf_xmp_meta_status`) is the first failure since the packet's making or its last parse or clear.
  `lf_xmp_serialize` and `lf_plan_update` refuse a packet whose status is a failure.
- **A query's values are views** into the packet, valid until it is next changed, parsed or destroyed.
- **Schemas**: each packet keeps its own table - the standard schemas under their usual prefixes, which
  `xmp_registry.c` holds with the aliases, and those registered on it or met in a packet it parsed - so packets share
  no state.
- **Padding** of 0 when serializing means 2048 bytes.
- **Where the packet is**: `lf_read_packet` reads it where an update would write it and where the scans find it - a
  JPEG XL's last `xml ` box, decompressed when it is Brotli by the decompressor given, else by libfiles' bounded
  decoder, but none in a bare codestream; a HEIF's XMP item attached to its primary image; an AIFF's last APPL `XMP `
  chunk; a FLAC's in a leading ID3v2 tag. A result whose `readable` is 0 means the packet is unknown, not absent.

## Where libfiles differs on purpose

libfiles reads as the reference readers do - the XMP Toolkit, libheif, libjxl and, for media, FFmpeg - but for these,
each commented where the code makes it:

- **XMP**: only real control-character escapes become spaces, where the toolkit blanks `&#xA9;` and its like too
  (`count_control_escape`, `xmp_xml.c`). A DOCTYPE and its internal subset are skipped, so the entities it declares
  are undefined (`parser_doctype`).
- **HEIF**: the scan refuses what libheif refuses, by libheif's own security limits (`LF_HEIF_MAX_*`, `scan_heif.c`),
  a colour profile over 100 MiB among them. Where libheif sets no bound, libfiles does: a meta box over 64 MiB, or more
  than 65536 top-level boxes, is refused, and a metadata item or ICC profile over 16 MiB is left out.
- **JPEG XL**: the headers are read from at most 8 MiB of the codestream (`LF_JXL_MAX_HEADER_BYTES`), which no header
  libjxl writes comes near, and their reads together come to no more than eight times that; a metadata box over 16 MiB
  stops the boxes. The boxes are otherwise taken as libjxl hands them through its box events: a fault anywhere ends
  them there, and the last of each kind wins.

## Where this lives

Sources are in `src/`, and the public headers in `include/libfiles/`, one per subject.

- **Base**: `lf_base.c` and `lf_base.h` (`lf_trap`, `LF_CHECK`, `lf_arena_restore_keeping`), `lf_file.c` and
  `lf_file.h` (`lf_file_ok`), `draft.c`, `text.c`, `dates.c`, `gps.c`, `number_text.c` and `types.c`; `result.h` and
  `types.h`.
- **Identification**: `identify.c` (`rows[]`, `lf_identify`, `lf_identify_file`, `lf_file_types`).
- **Still scan**: `scan.c` (`lf_scan`, `lf_read_part`, `lf_scan_pack`, `lf_scan_folder`), and a scanner per container
  from `scan_gif_bmp.c` to `scan_webp.c`.
- **Media scan**: `media.c` (`lf_scan_media`), `media_audio.c`, `media_video.c` and `media_tags.c`, a scanner per
  container in `scan_media_*.c`, the parsers it shares with the writers - `asf_parse.c`, `flv_parse.c`, `mp4_parse.c`
  and `riff_parse.c` - and `mpeg_parse.c`, which the MPEG scanners share.
- **Metadata**: `exif.c`, `exif_listing.c`, `exif_write.c` (`lf_make_exif`), `tiff_editor.c`, `iptc.c`, `icc.c` and
  `id3.c`, and libexif's port in `libexif_*.c`.
- **XMP**: `xmp_meta.c` (`lf_xmp_meta_create`, `lf_xmp_meta_parse`), `xmp_xml.c`, `xmp_rdf.c`, `xmp_registry.c` and
  `xmp_serialize.c` (`lf_xmp_serialize`).
- **Properties**: `properties.c` (`lf_read_properties`, `lf_properties_of_still`, `lf_properties_overlay`) and
  `photo_values.c`, its value rules declared in `photo_internal.h`.
- **Updates**: `write.c` (`lf_plan_update`, `lf_read_packet`, `lf_write_in_place`, `lf_write_updated`, and the
  writers' `lf_serialize_packet`), a planner per format in `write_*.c`, `legacy_photo.c`, and `md5.c` for the digest
  Photoshop keeps beside IPTC.
- **Decoding**: `decode.c` (`lf_decode`, `lf_decode_info`, `lf_decode_into`), a decoder per codec in `decode_*.c`, and
  `pixels.c`.
- **HDR**: `hdr.c` (`lf_map_hdr_to_sdr`, `lf_carry_sdr_edit`), `gain_map.c` (`lf_make_gain_map`) and
  `jpeg_gain_map.c`.
- **Encoding**: `encode_jpeg.c` (`lf_jpeg_encoder_create`, `lf_jpeg_transformer_create`), `encode_jxl.c`
  (`lf_transcode_jpeg_to_jxl`, `lf_reconstruct_jpeg`), `encode_avif.c`, `encode_png.c` and `encode_webp.c`, and
  `jpeg_carry.c`, which carries a JPEG's descriptive segments into a re-encoding.
- **Documents**: `document.c` (`lf_decode_document`, `lf_document_keeper_init`) and `document_*.c`;
  `encode_document.c` (`lf_encode_document`) and `encode_document_*.c`.
- **Raw**: `raw.c` (`lf_scan_raw`, `lf_load_raw`), `raw_listing.c` and `raw_rules.c`, and the fenced adapters
  `raw_libraw.cpp` and `dng_xmp_sdk.cpp`.
- **Codec glue**: `codec_memory.c`, `jxl_runner.c`, `zlib.c`, `brotli.c`, and the stubs, `*_none.c`.
- **The build**: `CMakeLists.txt`, `cmake/pixels_sources.cmake`, `cmake/version.h.in`, `cmake/arch.cmake`,
  `cmake/nasm.cmake`, a recipe per codec in `cmake/`, and the pins in `cmake/dd-dependencies.json`.
- **The tests**: `tests/`, with `lft_check_round_trip`, `lft_interrupted_states` and `lft_patch_states` in
  `tests/lf_test_support.c`.
