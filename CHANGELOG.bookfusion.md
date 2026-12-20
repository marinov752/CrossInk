# BookFusion sync changelog

Changes of the native BookFusion sync feature in this CrossInk fork (Xteink X4 Pro builds and the X4 Pro simulator).

## Unreleased

### Added

- Updates come from this fork: X4 Pro release builds check this repository's latest GitHub release under
  Settings > System > Check for Updates. Releases are numbered `<CrossInk version>.<build>` (v2.0.0.1, ...) and
  made by the "BookFusion X4 Pro release" workflow.
- Settings > System > BookFusion, right after Sync Server: account status, Sign in / Sign out, the two sync options
  below and the last sync result.
- "When opening a book or waking": Automatic (default: go to the BookFusion position when only BookFusion changed,
  ask when both changed), Ask first (always ask before moving) or Manual (no automatic check).
- "When closing a book or sleeping": Automatic (default: send the position to BookFusion) or Manual (the position is
  kept on the device and sent by the next manual sync).
- Sign in to BookFusion on the device: the screen shows the BookFusion page, a code and a QR code to open on a
  phone. CrossInk waits for the approval, then shows the BookFusion user name.
- If the BookFusion plugin from Plugin Hub is already signed in, "Use BookFusion plugin sign-in" takes over its
  sign-in after checking it with BookFusion, so no second sign-in is needed.
- Sign out asks for confirmation, then removes the sign-in and the per-book sync state from the SD card. The sync
  options stay.
- The sign-in is stored in `/.crosspoint/bookfusion.json`, scrambled with the device key so it cannot be reused on
  another device. The web file manager, WebDAV and plugins cannot read or change this file.
- Reading position sync for EPUB books from the BookFusion library (books that carry the BookFusion plugin's
  `<book>.meta.json` file). Positions use the same EPUB CFI format as the BookFusion apps, so the phone, web and
  e-reader open each other's position on the same paragraph.
- When a book opens (after the first page is shown), CrossInk asks BookFusion for the book's position. If only
  BookFusion changed, the book moves there and a short "BookFusion: moved to NN%" note appears. If both changed, or
  "Ask first" is set, a prompt shows the BookFusion time and lets you continue there or stay here. A position from a
  different copy of the book is not used.
- When a book closes, its position is saved on the SD card and sent to BookFusion in the background; on sleep,
  positions not yet sent are delivered before the device sleeps (up to about 10 seconds). A newer position from
  another device is never overwritten.
- Books without the BookFusion file are matched by title against the BookFusion library when opened (at most once a
  day per book while no match is found; "sync now" tries at once). A match is remembered.
- "BookFusion: sync now" in the reader's Location menu and in Sync & Transfer: sends this book's position and checks
  for a newer one. Outside a book it sends every position not yet delivered.
- "BookFusion: sync now" and "BookFusion: sync & sleep" can be set for the power button, the Home key presses and the
  side buttons.
- Automatic sync is skipped when the battery is below 20 %, no Wi-Fi network is saved or memory is low, and waits
  10 minutes after a failed Wi-Fi connection. Manual sync ignores the battery and the wait. Wi-Fi is switched off again
  after a sync that turned it on.
- A short sync log for troubleshooting is kept in `/.crosspoint/bookfusion/sync.log` (no sign-in data). It also
  notes when a waiting position was not sent (for example low battery or Wi-Fi in use).
- Moving or renaming a book on the device moves its BookFusion file with it.
- If a book opens at its start because CrossInk lost its own saved position, and nothing was read yet, the
  BookFusion position is used again (moved to, or offered in the prompt) instead of the start being sent to
  BookFusion.
- Closing the "continue from" prompt without choosing (Back or a tap outside) decides nothing: the prompt comes back
  next time. Only "Stay here" keeps this device's position.
- When a position cannot be sent because BookFusion holds a position from another copy of the book, the reader says
  so, also after an automatic check.
- Highlights & notes sync (Settings > System > BookFusion > "Highlights & notes", On by default). Clippings and
  BookFusion highlights of a linked EPUB are kept in step both ways, with the same triggers as positions: after the
  position check when a book opens, when it closes or the device sleeps, and on "BookFusion: sync now".
  - A BookFusion highlight becomes a clipping at the same passage; a new clipping is sent to BookFusion with its
    chapter, offsets and surrounding text. A clipping that already exists on BookFusion (same place, or the same
    text in the chapter) is matched instead of sent twice, also after a lost reply.
  - Notes and colours made on BookFusion come to the device; later edits there follow. A clipping's note is shown
    under its text when you open it in the clipping list, and "Note" in the clipping's menu (hold Confirm) edits
    it or adds one; the next sync sends it. When both sides changed a note, both texts are kept, one per line.
    A note BookFusion has cut short, one with several lines, or one longer than the keyboard screen shows (280
    bytes) is edited on BookFusion. A note is never dropped or cleared by the sync, and a note that does not fit
    is kept in the recovery file. A note this device sent that another device later replaced (and that the new
    note does not contain) is kept there too, as `note_replaced`.
  - A clipping BookFusion does not have (its text was not found in this file, or BookFusion refused it) keeps its
    note on the device under "Note (only on this device):"; editing the note tries the clipping again.
  - A note or colour change that BookFusion did not take because it changed there too (or the highlight is gone)
    waits for the next opening of the book, which merges both notes; exits and sleeps do not switch Wi-Fi on for
    it again.
  - Deletions are mirrored only for highlights that were synced before. A clipping removed on the device deletes
    the BookFusion highlight unless it was edited there since. A highlight deleted on BookFusion removes the
    clipping only after two complete lists in a row miss it; an empty, failed, partial or suspicious list never
    removes anything. With "Ask first", such removals wait for a manual sync.
  - When a passage has two clippings (for example its import and the same passage highlighted on the device),
    removing one of them keeps the BookFusion highlight: the remaining clipping carries it, with its note.
  - Removing an imported clipping leaves no deletion for the CrossPoint clipping sync (BookFusion is told
    through the highlight sync).
  - Every clipping removed because of BookFusion is first written to
    `/.crosspoint/bookfusion-recovery/removed-clippings.jsonl` with its text and note.
  - Highlights are placed by BookFusion's offsets when the text there matches, else by the quote and its context.
    Highlights that cannot be found are remembered and counted, not imported elsewhere. When BookFusion's offsets
    do not hold in this file, the book is treated as a different copy and no highlight is written either way; no
    clipping is sent before a BookFusion list has confirmed the file. KOReader highlights whose offsets fall a few
    units short after an emoji are placed by their quote and do not count against the file.
  - A clipping without a saved time is sent with the time of the sync.
  - Status and notes mention highlights, for example "BookFusion: synced · highlights: 3", also after "sync now"
    on Home and "sync & sleep".
  - A book whose highlight deliveries failed three times in a row waits for its next opening or a manual sync. A
    delivery that could send nothing because BookFusion's list came back incomplete counts as failed.
  - The sync state lives in `/.crosspoint/bookfusion-hl/` and is kept when you sign out, so a deletion made
    meanwhile still reaches BookFusion later.
  - Limits: up to 2000 BookFusion highlights per book are read, and imports stop at 224 clippings per book.
    Books split into parts by CrossInk are not synced.

- Recovery over USB (X4 Pro): an update from the SD card or over Wi-Fi installs into the other app slot (app0 at
  0x10000 or app1 at 0x650000) and points the boot data at it, so writing only `firmware.bin` at 0x10000 may leave
  the device starting the slot it was using. To go back to a known build with esptool, write
  `firmware.factory.bin` at 0x0 (bootloader, partition table and `boot_app0` at 0xe000, which resets the boot data
  to app0), or erase 0xe000-0xffff together with the `firmware.bin` write at 0x10000. A crashing update is not
  rolled back by itself; the crash report screen and the SD recovery mode (hold Down while pressing Power) still
  work.

### Security

- BookFusion connections now check who the server is. The certificate must come from the certificate authority
  BookFusion uses (Sectigo's root, or the USERTrust root that vouches for it), name `www.bookfusion.com` and be in
  date. Before, the connection was encrypted but accepted any certificate, so a fake Wi-Fi hotspot could read the
  sign-in and the notes. A connection that fails the check sends nothing: the sync fails like "server unreachable"
  and the changes wait for the next sync. If BookFusion ever moves to another certificate authority, sync stops
  until a firmware update brings the new one. This covers the sync, the highlight sync, the sign-in screens and the
  BookFusion plugin's own requests. Not covered yet: a book download that a plugin page starts from the browser
  during File Transfer. Not yet run on the device: the check uses the device's own TLS library, which was tested
  against BookFusion's certificate chain on a computer only (`test/bookfusion_tls`). If every sync fails with
  "server unreachable" after an update, build with `-DCROSSINK_BOOKFUSION_TLS_PINNING=0` and report it.
- The memory check before a BookFusion connection now counts what the certificate check needs (about 28 KB more,
  normally taken from the large memory). With too little memory the sync reports low memory instead of failing
  half-way through the connection.
- A sync needs the clock to be set (the certificate dates are checked against it). When the clock was never set,
  the first request waits up to 8 seconds for the network time (never longer than the request itself may take, so
  the delivery before sleep keeps its time limit); if none arrives, nothing is sent and the next sync tries again.
  The wait counts as part of the request's time: a request that waited gets only the time that is left.
- After the device was switched off, its clock continues from the time it was switched off. The first BookFusion
  request then waits up to 3 seconds for the network time, so a certificate BookFusion renewed in the meantime is
  not refused as "not valid yet". Without a time service the request is sent with the old clock.
- File Transfer (the web file manager, WebDAV and plugin pages) no longer hands out a plugin's `token.json`, the
  plain-text sign-in of the BookFusion plugin. Before, anyone on the same Wi-Fi could download it while File
  Transfer was on. The plugin's sync and "Use BookFusion plugin sign-in" keep working. Known effect: the
  plugin's page in File Transfer asks for that file to see whether it is signed in, so it now always shows "Not
  signed in" (as it already did with the default settings); signing in again there is not needed.
- All BookFusion folders on the card (`/.crosspoint/bookfusion`, `bookfusion-hl`, `bookfusion-recovery`) are closed
  to File Transfer and to plugins, also with "Show hidden files" on. Before, only the sign-in file was; a device on
  the same Wi-Fi could read note text or change the sync records. `bookfusion/sync.log` stays readable. Builds for
  other devices (without BookFusion) keep protecting only the sign-in file, as before.
- Sign out now also deletes the highlight sync records and the recovery file with note text. The confirmation says
  that positions and notes not sent yet are removed from the device. If some files cannot be deleted, the Last
  sync line says so (the sign-in itself is removed first in every case).
- The recovery file (`bookfusion-recovery/removed-clippings.jsonl`) no longer grows without limit: at 256 KB it
  becomes `removed-clippings.1.jsonl` (replacing the previous one) and a new file starts.

### Changed

- Image descriptions inside books no longer shift the reading position used for sync. Page numbers and saved
  positions are unchanged. The book layout cache (including half-built chapters) is rebuilt once after the update.

### Fixed

- Reading after a BookFusion sync no longer shows "Indexing" every page or two. On the device the largest free
  block of fast memory still comes back split after each Wi-Fi session (about 31 KB instead of 55 KB, until a
  restart; see the `radio#N` lines in `sync.log`), and the background layout of the next pages waited for 32 KB, so
  each new page was laid out on the page turn behind the popup. Those 32 KB were room for the chapter's 32 KB
  decompression buffer, which on the X4 Pro goes to the slower memory, and the rest of a layout step only takes
  small blocks of fast memory. The background layout now needs a 20 KB block when the slower memory has room for
  that buffer (32 KB otherwise). The layout on the page turn never asked for the block and kept working with it
  split.
- Reading after a BookFusion sync should no longer show "Indexing" every page or two until a restart. A sync could
  leave the device's largest free block of fast memory split for the rest of the session: small allocations made
  while Wi-Fi was on stayed behind between its buffers, and the reader then had no block big enough to lay out the
  next pages in the background. While BookFusion has Wi-Fi on, ordinary allocations now go to the larger, slower
  memory, Wi-Fi uses fixed send buffers (and 4 receive buffers, as before), and the network parts that are made
  once and then kept (the radio and crypto hardware locks, interrupts and channels) are made at startup. The block
  is expected to be whole again once Wi-Fi is off, but the device does not prove it: `sync.log` shows, for each
  Wi-Fi session, the largest block before, right after and once it is over (`radio#N blk=before>after>settled`) and
  the lowest free memory and largest block while Wi-Fi was on (`low=free/block`). The guarantee is the safety net:
  if the block still comes back split and a chapter's layout waits for it (also right after a jump to a chapter
  that is not laid out yet), the reader restarts once on the same page and skips the BookFusion check it just ran
  (`heap_restart` in `sync.log`). While Wi-Fi is on, the memory check before each request counts the slower memory
  the connection now uses, so the fixed send buffers do not turn a sync with a heavy book open into a low-memory
  failure.
- Moving to a BookFusion position in a chapter that is not laid out yet now ends on the page with that position, also
  when the chapter takes long to lay out (SD font, hyphenation). Before, Wi-Fi stayed on for the highlights while the
  chapter was laid out, the reader ran out of memory and restarted at the chapter start, and closing the book then
  sent that chapter start to BookFusion over the position from the other device. Wi-Fi now goes off before the
  chapter is laid out and the highlights sync after the move. If the move is still cut short (a restart, a crash or
  a power loss), the page CrossInk reopens on is not sent unless you turn a page, and the next open goes back to the
  BookFusion position.
- "Sync now" on a book that is not yet matched to the BookFusion library no longer reports "low memory" after the
  match: it syncs the book right away.
- Opening a picture-only chapter at a BookFusion position no longer lands several pages past it.
- Positions that BookFusion kept refusing no longer hold back the delivery of other books' positions.
- BookFusion no longer switches Wi-Fi on or off while a Nearby transfer, the file-transfer hotspot or another Wi-Fi
  screen uses the radio, and the delivery after closing a book waits for the Home screen.
- "Sync now" outside a book reports the most important result (sign in again, refused, network) instead of the last
  one; "Sync & sleep" records its result in the Last sync line.
- A "syncing..." note no longer stays on screen after its sync was cancelled.
- Signing out stops a running sync first, so its results cannot be recorded for the signed-out account.
- Shorter sync messages that fit the screen width.
- The Last sync line in Settings > BookFusion shows the date and time next to its label and the result on its own
  line below, so a long result no longer covers the label or runs off the screen.
- When BookFusion refuses a position sent automatically because the book is no longer in the library (or for another
  reason), the Last sync line now says so. "Sync now" reports a deleted book as "book not in your library" instead of
  "did not accept the position".
