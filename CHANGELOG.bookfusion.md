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
  The wait counts as part of the request's time: a request that waited gets only the time that is left. A wait that
  is cut off (a page turn is laid out first, or the book is closed) counts too: the next request waits only for
  the rest of the 8 seconds, not for 8 more.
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

- A chapter no longer stays "Chapter incomplete" because its copy on the SD card was damaged. CrossInk keeps an
  unpacked copy of each chapter on the card; on an X4 Pro one 512-byte block of such a copy once read back as
  bytes of another file, and the chapter then ended early on every open. Unpacking now checks the data against
  the book's own checksum (CRC-32) and reads the copy back before keeping it (one more try, then the chapter
  fails to open as before). A kept copy is used only while its size still matches the book. When a kept copy
  stops at broken markup, it is read once and compared with the book's checksum. If it differs, the chapter is
  unpacked again and laid out once more; the pages already shown stay readable meanwhile, and if unpacking
  fails the earlier layout is kept. If it matches, the book itself is malformed and the "Chapter incomplete"
  page appears as before, without unpacking anything. The check runs at most once per chapter while the book
  is open. Publisher fonts unpacked from the book are reused from the card when their size and checksum match,
  instead of being written again in every reading session (in books that may obfuscate fonts, the checksum of
  the decoded font is used).

- Pictures left out of a chapter because memory was low come back. The layout of such a chapter (without its
  pictures) used to be kept on the SD card for good, so the pictures stayed missing until the book's cache was
  cleared. It is now marked, and the next time the chapter is opened with enough memory it is laid out again with
  its pictures, once. The reader stays at the same place in the text; the page can start a few lines earlier,
  because the pictures move the page breaks. While memory stays low the chapter opens as before, without waiting.

- PNG and GIF pictures are no longer left out of chapters after a BookFusion sync. On the X4 Pro a Wi-Fi session
  leaves the largest free block of fast memory at about 31 KB until the next restart, and a PNG or GIF was laid
  out and drawn only with a 48 KB (44 KB) block of it, so every such picture of a chapter laid out afterwards was
  missing. That block is the picture's decoder and the buffer used to read it from the EPUB, and on the X4 Pro
  both come from the extra memory (PSRAM). The check now asks the extra memory for the block and the fast memory
  only for the small rest, as it already did for JPEG. Other devices keep the old check.

- Unsent work is no longer left waiting for the next sleep. Opening File Transfer (or another screen that uses
  the radio) right after closing a book cuts that sync off, and File Transfer restarts the device, so the
  position stayed on the device until the next sleep or book close. Now the Home screen looks for unsent
  positions and highlight changes each time it comes to the front, which includes the first Home screen after a
  restart, and sends them. It does this at most once a minute, and it leaves a position that BookFusion holds
  back because another device wrote a newer one (that is settled when the book is opened).
- A jump to the BookFusion position that stops a few pages early is finished later. When the chapter's layout
  made no progress for 20 seconds, the page shown was recorded as the place of the BookFusion position, so the
  book stayed a few pages early and never corrected itself. Now the jump stays open: closing the book on that
  page sends nothing and the next open goes to the BookFusion position again. Turning a page ends it, and the
  page read on to is sent as usual. The page turn ends it on the SD card at once, so a reader that stops
  without closing the book (a crash, a restart, an empty battery) no longer goes back to the BookFusion position
  on the next open after you read on.
- Reading comes first. Turning to a page that is not laid out yet (a new chapter, or past the pages laid out so
  far) while BookFusion had Wi-Fi on could leave the layout short of memory: the page froze, a loading message
  appeared, the reader restarted and that sync was lost. Now the layout stops the sync at once and the page is laid out
  with the memory back as soon as Wi-Fi is off: normally well under a second. A sync stuck while connecting
  cannot be stopped at once: the page then waits up to 10 seconds for Wi-Fi to go off (a second time, up to 10
  seconds more, if that layout still ran short). The reader does not restart. If a
  layout still ran short of memory while Wi-Fi was on, it is laid out again once Wi-Fi is off instead of restarting
  or stopping at the "last readable page". The sync runs again by itself about 5 seconds after the last page turn
  (`open ... skip:layout` in `sync.log`, then the usual lines); a manual sync that was stopped this way is repeated
  too.
- BookFusion no longer starts an automatic Wi-Fi session while a page is being laid out (the check when opening a
  book waits until the chapter's layout has stopped a few pages ahead) or while the reader is short on memory
  (under the 44 KB a page layout needs, or the chapter's layout already waits for memory: `skip:low_memory`, tried
  again later). Closing the book and sleeping still deliver.
- Home looks for unsent work at most once a minute also when what is queued cannot be sent automatically (a
  book whose highlight deliveries failed 3 times waits for its next open or a manual sync). Before, every return
  to Home read the queue from the SD card again.
- Automatic syncs have a time limit of 30 seconds each (the check on open, the title match, the highlights step and
  the delivery after closing a book). What was not sent stays queued for the next sync.
- The reader no longer restarts itself when memory is fragmented after a sync (the `heap_restart` safety net is
  removed).
- A check on open that could not start (low memory, Wi-Fi in use by another screen, the Wi-Fi pause after a failed
  connection) is tried again every minute while the book is open, instead of being given up for that open. A check
  that was cut off before BookFusion answered no longer blocks the next one for 20 seconds, so reopening the book
  right away checks again.
- A sync that does not stop within 5 seconds (stuck while connecting) is cut off once: closing the book, sleeping
  or opening a Wi-Fi screen right after no longer waits another 5 seconds each. When the cut-off sync has ended,
  Wi-Fi is switched off; before, it could stay on until the next restart.
- Notes and highlight state of a book are no longer replaced by an empty file when the book's highlight file
  (`/.crosspoint/bookfusion-hl/b<book id>.map`) cannot be read. Notes typed on the device that were not sent yet,
  and deletions not sent yet, exist only in that file. What happens now:
  - A damaged file is kept on the SD card as `b<book id>.map.bad` (then `.bad1` to `.bad3`) and sync goes on with
    a new file; highlights and notes on BookFusion are paired again at the next sync. `sync.log` shows
    `hl:map_set_aside`. When all four names are in use and the file is damaged again, nothing is moved: the
    highlights and notes of that book stop syncing and its notes are not shown, with no message on screen
    (`hl:map_set_aside_failed` in `sync.log`), until the `.bad` files of that book are deleted or moved off the
    card.
  - A file that could not be read just now (not enough memory, a read error) is left alone and tried again at the
    next sync. Nothing is sent or changed for that book meanwhile (`hl:skip:map_unreadable` in `sync.log`). This
    now also holds when the SD card fails while the file is opened or checked: a file counts as damaged only
    after every copy of it was read to the end and its checksum is wrong. Before, such a read error moved a good
    file aside as `.bad` and the book started over.
  - A file written by a newer firmware version (after going back to an older one) is left exactly as it is. The
    book's highlights and notes wait, and its notes are not shown for editing, until a firmware that can read the
    file is installed again. Before, every such book would have started over with an empty file.
- A highlight deleted on the device no longer comes back after one bad reply from BookFusion. If the deletion had
  not been sent yet and BookFusion answered once with an empty or outdated list, the device forgot the deletion and
  the next sync brought the highlight back. The deletion now waits; it is only given up after two complete lists in
  a row do not have the highlight (then it is gone on BookFusion anyway).
- A note edit that BookFusion refuses is no longer undone. The next sync used to put the old note from BookFusion
  back over the one typed on the device. The typed note now stays on the device; it is sent again when you change
  it, and if the note changes on BookFusion as well the two are joined.
- A long note written in a BookFusion app is no longer overwritten after a clash. When a note was changed on both
  sides and the two texts do not fit one note, BookFusion keeps its note and the device keeps its own, shown as
  "Note (edit it on BookFusion)". The device no longer offers to edit it, because that edit replaced the long note
  on BookFusion. Shorten the note on BookFusion and the next sync joins the two. The note can also be edited on
  the device again once BookFusion holds the same text as the device, or after the highlight was deleted on
  BookFusion and created again from the device with its note.
- A highlight is no longer deleted from BookFusion without a record that you deleted it on the device. A new
  highlight whose reply from BookFusion was lost, and whose clipping then went missing on the device without such
  a record (the book file was moved, or the record could not be written), was deleted on BookFusion at the next
  sync. It now stays on BookFusion and the clipping comes back at the next sync. If the highlight had not reached
  BookFusion yet, it is sent first. So a clipping you deleted yourself, whose deletion record could not be written
  (an SD write error, or more than 1024 deletions of one book waiting), comes back on the device and on
  BookFusion; delete it again.
- A reply from BookFusion without its highlight count is no longer taken for the whole list. The device decides
  that a highlight was deleted on BookFusion, and sends new highlights and deletions, only from a complete list.
  A list counted as complete when the `total-count` header was missing, was not a number, or was smaller than the
  list. Now the header must be there once, be a plain number and equal the number of highlights read. Otherwise
  the list is partial: nothing is removed, created or deleted from it, and imports and note changes still apply.
- One highlight with a very long note or quote on BookFusion no longer stops a book's new highlights and deletions
  from being sent. A highlight larger than 24 KB made the whole list count as partial, and after three such
  deliveries the book's automatic sending paused. The device now reads such a highlight's id, position, colour,
  dates and note fingerprint and treats the list as complete. The highlight itself is not shown on the device
  (its text is too long to load) and is left unchanged on BookFusion.
- A highlight list too large for the device is now named in `sync.log` as `list_too_large` instead of looking
  like a partial list or a lost connection (a reply over the size limit reads `http=-13 hl:list_too_large`). The
  limits are 2000 highlights per book and a 6 MB reply. BookFusion
  sends a book's whole list in one reply and has no second page, so the device does not ask for more: imports and
  note changes from the part it read still apply, and nothing is created or deleted for that book.
- Deleting a book's only highlight (or all of them) in a BookFusion app now reaches the device. A list in which
  every synced highlight of the book is missing looks like a faulty reply, so nothing was removed, however often
  it came back, and a note typed on such a highlight was never sent. The device still removes nothing on its own.
  After the third list in a row that says the same, it asks once on the status line ("BookFusion: deleted there,
  sync now to remove: N"). A manual sync after that removes those clippings, with a copy in the recovery file
  first, as long as the list still says the same. A highlight with a note typed on the device is not removed: it
  is created on BookFusion again with that note. A list that differs, or a normal one, starts the count over.
- Highlighting a passage again after its clipping went missing no longer makes a duplicate. If a synced clipping
  disappeared from the device without a deletion (for example the book file was moved) and you highlighted the
  same passage again, the next sync brought the old highlight back as a second clipping and created the new one
  as a second highlight on BookFusion. The new clipping now takes the place of the old one and keeps its note; a
  note typed on the new clipping is sent as an edit.
- A highlight deleted on the device while the book was held as "another copy" is still deleted on BookFusion
  later. The sync that found the other copy used up the deletion records without acting on them, so once the
  right book file was back the deleted highlights returned. The records now stay until a sync acts on them.
- A highlight or note that could not be prepared for sending because memory ran out is no longer sent
  incomplete. It waits for the next sync.
- The device backs off when BookFusion is overloaded. When BookFusion answers a highlight request with 429 (too
  many requests) or 503 (unavailable), the sync stops at that answer instead of sending up to 32 more requests,
  and what was not sent stays queued. Automatic syncs then wait for the time BookFusion asked for in
  `Retry-After` (5 minutes if it gave none, never less than 30 seconds or more than 30 minutes); `sync.log` shows
  `hl:server_busy wait=<seconds>s` and then `skip:server_busy`. "BookFusion: sync now" does not wait. The wait
  holds back every automatic sync, the reading position included, and shows no message. It ends early when
  BookFusion answers a "BookFusion: sync now" of highlights normally (`hl:server_busy_over` in `sync.log`).
- Highlights and notes waiting to be sent are no longer forgotten. The device keeps a list of books with highlight
  work (`/.crosspoint/bookfusion-hl/pending.bin`). That list dropped the oldest book once 64 were waiting, and a
  list that could not be read counted as "nothing to send", so those books' changes waited until the book was
  opened again. Now no book is dropped, a list that cannot be read is rebuilt from the books' highlight files
  (`hl:pending_rebuilt` in `sync.log`), and a power cut between saving a change and listing the book leaves the
  book listed.
- Page turns go before highlight sync. After a sync, the device works through the highlight list on the reader's
  own loop, one chapter at a time, and a page turn pressed during a chapter had to wait for it. Now that work
  starts only when no key press or page turn is waiting and the page has been on screen for 1.5 seconds, and
  never while a page is being drawn. A chapter that has started still runs to its end, so one page turn can
  still be late; new highlights appear a moment after you stop turning pages.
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
  the lowest free memory and largest block while Wi-Fi was on (`low=free/block`). If the block still comes back
  split, the reader no longer restarts itself (see "Reading comes first" below): the chapter is laid out page by
  page, and BookFusion starts no automatic Wi-Fi session while the layout waits for memory. While Wi-Fi is on, the
  memory check before each request counts the slower memory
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
- An X4 Pro firmware built on a PC (`pio run -e x4-pro`) now also looks for updates in this fork. Before, only the
  firmware made by the release workflow did; a local build would have offered upstream CrossInk updates, which
  remove BookFusion sync.
- Releases: the release workflow only runs from the `bookfusion` branch, gives the build no access token, uses
  actions pinned by commit, and refuses a version that is not above the latest release (so "latest" cannot move
  backwards after a deleted tag or a run from an old state).
- The book layout cache of this fork now has its own marker instead of its own version number, so it can no longer
  be confused with a cache written by upstream CrossInk after the next CrossInk merge. The layout cache is rebuilt
  once after this update (each chapter shows "Indexing" once); reading positions, clippings and highlights are not
  affected.
- The "BookFusion: sync now" and "BookFusion: sync & sleep" shortcuts keep working after the next CrossInk merge.
  They were saved in the settings as the numbers CrossInk gives its own next two shortcut actions; they now use
  reserved numbers. Shortcuts you already set are moved over once when the settings are loaded.
- The support information export shows the version of a release of this fork (for example 2.0.0.1) instead of
  "unknown".
- The highlight line in `sync.log` (`hl:push ...`) is no longer cut short when the counts are large.
- `sync.log` now tells why a highlight list request failed instead of a bare `http=-1`: `-11` no connection, `-12`
  the SD card refused the file, `-13` the list is over the size limit, `-14` the connection ended before the whole
  list arrived, `-15` stopped (sleep, cancel or out of time); `-1` stays for other connection errors. The firmware
  log adds the time taken and the bytes received.
