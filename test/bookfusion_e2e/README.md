# BookFusion sync: simulator end-to-end scenarios

Drives the headless X4 Pro simulator (`env:x4-pro-simulator`) through the BookFusion sync flows of
DESIGN 4, 5.2 and 5.4-5.6 against a mocked `www.bookfusion.com`, and checks the result in three
places: the HTTP requests the firmware sent (method, URL, headers, JSON body), the files it wrote on
the simulated SD card (`/.crosspoint/bookfusion.json`, `bookfusion/book_101.json`, `pending.json`,
`unlinked.json`, `sync.log`, the `.meta.json` sidecar) and the firmware log. Screenshots
(PNG) are saved for the screens a person should look at.

No request can reach the real BookFusion server. Each run happens in a new user, mount and network
namespace (`unshare -rmn`) with no route out. `/etc/hosts` points `www.bookfusion.com` at
127.0.0.1, and a local HTTPS mock answers only the routes the scenario declares. Any other request
fails (`"unmatched": "fail"`) and fails the scenario. The token (`test-token`), user code and
device code are test values. The mock logs `Authorization` as `<redacted>`, and every scenario
checks that the firmware log contains none of them.

## Scenarios (`e2e.py`)

| id  | what is checked |
|-----|-----------------|
| s01 | Settings > System > BookFusion opens with no request. Choosing Manual in the opening-sync popup persists `openSync=2`. Signed-out and "sign in again" (needsRelink) variants render. |
| s01b | The "Last sync" row with a status (a typical one and one at the 96-byte store cap) leaves no ink in the 6 px left and right screen margins: the time is the row value, the status wraps below the label. |
| s02 | Sign-in: POST `/auth/device`, then token polls (pending, then slow_down adding 5 s, then the token), then GET `/profile`. The QR in the screenshot is compared module by module with the QR of `verification_uri_complete` (same QRCode library, version and ECC as `QrUtils`). The store gets the obfuscated token, accountId and username, and no personal profile fields. |
| s03 | Linked book, openSync=Automatic. The GET answers with a CFI for `TARGETWORD` (chapter 4, paragraph 25), produced with `bfpos_cli`. The reader jumps to spine 4, and the landed page `[first word, first word of the next page)` contains the target's source offset (both ends decoded with `bfpos_cli`). The "moved to N%" status is set. |
| s04 | One page forward, then back to Home: open GET, guard GET, then one POST whose cfi, chapter_index and page_position_in_book equal `bfpos_cli`'s encoding of that page's first word. The state is synced and `pending.json` is empty. |
| s05 | S (sleep) in the reader: guard GET and POST run while the sleep screen is up. After wake (more than 20 s later) one pull sees our own position echoed back and does not move. |
| s06 | Conflict: a failed POST (503) leaves the local position pending, then BookFusion moves elsewhere. On open the prompt appears. "Stay here" does not move and the exit pushes the local position. "Continue" jumps and drops the stale push. |
| s07 | openSync=Ask first: a prompt even though only BookFusion changed, and "Stay here" records the remote write. openSync=Manual: no request at all. |
| s08 | closeSync=Manual: no request on exit, and the push stays in `book_101.json` and `pending.json`. BOOKFUSION_SYNC (short power press) sends it from Home. Inside the reader it captures, pushes and sets "BookFusion: synced". The first two runs start from a settings file of the first fork firmware ("sync now" saved as 41, no `bookFusionShortcutIds` marker): the shortcut works and the file is rewritten with 240 and the marker. The reader run starts from a current file (240). A marked file holding 41 is not a BookFusion action: the press delivers nothing. |
| s09 | GET 401: needsRelink set, and the exit and sleep that follow send nothing. POST 404: notFound set, nothing more after reopening, exiting or sleeping. |
| s09b | After the automatic POST 404 of s09, `lastStatus` is "BookFusion: book not in your library". |
| s09c | A manual sync from Home (short power press = BOOKFUSION_SYNC) whose POST gets 404 reports "BookFusion: book not in your library" and stores notFound. |
| s10 | No sidecar: POST `books/search` with the OPF title, a unique normalised epub match writes the sidecar (`crossink-title-link`), then the pull runs. With no match there is no sidecar, the attempt is recorded in `unlinked.json`, and there is no new search on reopen. |
| s11 | BOOKFUSION_SYNC_SLEEP on a long power press (closeSync=Manual): guard GET and POST, then sleep. The long press is saved as the old value 42 and is moved to 241. |
| s12 | Highlights (stage 2): a highlight seeded in the mock's highlight store is searched for after the position pull and its jump, becomes a clipping of the book (its quote is in the clipping store), sync.log has counts only, the map is saved, and nothing is written back on exit. |
| s13 | Highlights Off (stage 1 only, UP-9): with a highlight seeded in the mock, opening the book, the reader sync button, exit, and sync-and-sleep send no request to /api/user/highlights, write no highlight state (evidence aside) and no hl: line to sync.log, and import nothing; positions still sync. |
| s14 | Slow device (simulated: 140000 bytes of internal heap, 96000 of them held while the radio is up, 1 s per laid-out page): the open pull jumps into chapter 4, which is not laid out yet. The radio goes off before the chapter is laid out (no low-heap abort), the jump lands on the page holding `TARGETWORD` (17 s after the jump) and records it (`syncedLocalCfi`), the highlight follow-up runs after the landing, and Back without a page turn sends no POST. A fast reopen plus one page turn pushes the next page, which bounds the landed page. |
| s14b | The same jump with the old radio order (`CROSSINK_SIM_BF_JUMP_KEEPS_RADIO=1`: the highlights job starts on the kept radio while chapter 4 is laid out): the layout stops the highlights job and its radio goes off before the chapter is laid out, the reader does not restart, the jump lands on the target page, the highlights run again after the landing (`highlights skip:layout`, then `hl:list`), and Back sends no POST. |
| s15 | Radio session heap (simulated: 90000 bytes of internal heap with a largest block of 60000, 30000 held while the radio is up, one 64-byte allocation that outlives the session, 1 s per laid-out page): the open pull (GET 404) and its highlights job share one radio session. Its long-lived allocation goes to PSRAM, the largest block is 60000 again when the radio is off (`sync.log`: `radio#1 blk=60000>60000>60000`, with `low=` the lowest heap while the radio was on), the layout of chapter 1 is never paused after the session and lays out at least 5 pages in the background, and the close delivery logs a second session. |
| s15b | The same session with the old placement (`CROSSINK_SIM_BF_OLD_SESSION_POLICY=1`, the allocation stays in internal RAM after the radio's buffers): `blk=60000>30000` with plenty of free heap, the background layout pauses, and the reader does not restart (the `heap_restart` safety net is gone). It stays on its page with the 2 pages laid out, and Back sends the close delivery. |
| s16 | The split heap of s15b with a jump: the open pull (old placement, `blk=60000>30000`) jumps into chapter 4, which is not laid out yet, and its layout pauses for memory. The jump lands once, on a page past the chapter start, and is recorded. The reader does not restart, the automatic highlights follow-up starts no radio session while the reader is short on memory (`highlights skip:low_memory`, once), and closing the book after two page turns pushes one position past the target (one POST). |
| s17 | Reading first: the open pull's GET is answered after 8 s, and DOWN at 3.5 s leaves the title page for chapter 1, which is not laid out, with 44000 bytes free (the layout needs 45056). The sync stops at once, the radio is off within 1 s and before the chapter is laid out, there is no low-heap abort and no restart, `sync.log` has `open ... skip:layout`, and the pull runs again once no page was turned for 5 s (answered, `http=404`). Closing pushes the page read on to. |
| s17b | The same page turn while the open sync is stuck (`CROSSINK_SIM_BF_STUCK_MS=12000`: it does not look at the cancel, as DNS or a TCP connect): the layout waits for the radio (about 9.5 s here, bounded), then chapter 1 is laid out with no restart, the sync runs again later and Back sends one POST. |
| s18 | A job that does not notice the cancel (`CROSSINK_SIM_BF_STUCK_MS=14000`, as DNS or a TCP connect): closing the book cuts it off after one 5 s wait (radio revoked once, one `cancel_timeout`), closing the book again while it is still stuck does not wait again (under 1 s), the radio is switched off within 2 s of the job's end, and the next open connects by itself, pulls at once (the cut-off pull did not use up the 20 s limit) and switches the radio off again. |
| s19 | A stalled jump (`CROSSINK_SIM_BF_JUMP_STALL_PAGES=3`: the page shown is 3 pages short of the target and the refine sees no layout progress for 20 s): the stalled page is not recorded (`landPending` stays, no `syncedLocalCfi`, no "Jump landed"), Back there sends nothing, and the next open goes to chapter 4 again without waiting for the network, lands 3 pages on, on the page holding `TARGETWORD`, and records it. |
| s19b | The same stall, then one page turn and Back: one POST of the page read on to (before `TARGETWORD`), `landPending` cleared. |
| s19c | The same stall, then six page turns and the simulator quits inside the reader (no close, as after a crash or a restart): the first page turn clears `landPending` on the SD card ("Stalled jump ended by a page turn"), nothing is sent. The next open does not jump; Back sends one POST of the page the reader reopened on. |
| s20 | Unsent work on Home: Back to Home starts the close delivery (its guard GET answers after 6 s), the power button (File Transfer) takes the radio and cuts it off, Back leaves File Transfer (the simulator restarts to Home as the device does): Home finds the unsent position and delivers it (one POST, nothing pending), with no sleep. |
| s20b | The simulator ends 1.5 s into the close delivery (the restart into File Transfer): the position stays pending. The next boot starts on Home and sends guard GET + POST with no key pressed. |
| s20c | The synced card booted again sends nothing from Home. A pending push marked `conflict` is not sent from Home either (it waits for the book to be opened). |
| s21 | Sleep while a job is stuck (`CROSSINK_SIM_BF_STUCK_MS=14000`): one 5 s wait and one revocation, the reader's exit and the sleep delivery do not wait again (under 1.5 s from the cut-off to `deliver skip:busy_after_cancel`), and the queued position is sent by the open pull after the wake. |
| s22 | Images left out for low memory (simulated: 140000 bytes of internal heap with a largest block of 40000, under the 48 KiB a PNG is admitted with; the fixture with a PNG, `make_fixture_epub.py --images`): the layouts of the title page and of chapter 1 are finished without the picture and marked on the SD card (`<n>.bin.noimg`). Reopened with the same low memory the chapter is used as it is. Reopened with memory for images chapter 1 is laid out again, once, the picture is not left out, the mark is gone, the page is found from the saved place in the text and starts less than a page before the old one. The next open does not lay it out again. |
| s22b | The same on the title page: after the open with memory for images the picture is on the page (screenshot) and the mark is gone. |

Stage 2 (highlights and notes <-> clippings, `hl_scenarios.py`). The SD card is seeded in the firmware's own
formats (`bfhl.py`: clipping store v7, highlight map `b101.map`), and a phase that continues an earlier run
reseeds the mock's highlight store from that run's dump (`highlights.json`, `highlight_next_id`). Quotes and
notes are invented fixture text. Offsets are computed independently from the EPUB (`bfhl.chapter_texts`: the
firmware's source codepoints and BookFusion's UTF-16 units, style and script text counted only by BookFusion).

| id  | what is checked |
|-----|-----------------|
| h01 | Open (`fixture-hl.epub`): 3 remote highlights (after a body `<style>` and `<script>`, Cyrillic after an emoji and a decomposed letter, one with a note) become 3 scoped clippings keyed `<scope>bf<id>` whose source range covers the quote; 3 Paired map entries, the note kept; `hl:pull i3`, no quote or note in sync.log. Reopen: a search, no write, still 3 clippings, `i0`. Screens: the toast and the clipping list. |
| h02 | 3 local clippings (store format) and exit: exactly 3 POSTs whose chapter_index, start/end (UTF-16), quote_text, quote_prefix/suffix (32 units) and added_at equal the values computed from the EPUB; the map pairs each with the created id; reopen and exit again: no write. |
| h02x | The same run's clipping that has no source range (placed by its unique quote): offsets, prefix and suffix. |
| h03 | Adoption: a local clipping with the same anchors as a remote highlight, and one with the same quote at other offsets: no POST, both Paired, no import copy. |
| h04 | Notes: a local note change (written to the map the way the note editor stores it) is PATCHed; a remote note change (updated_at bumped) replaces the local note, and the replaced device note is kept in the recovery file (`note_replaced`); both changed: the merged note `local\n[BookFusion] remote` is PATCHed and stored on both sides. |
| h05 | Deleting an imported clipping in the clipping list sends one DELETE at exit. A highlight deleted on BookFusion: kept after the first complete list (missCount 1); a 500, a truncated (total-count) and an empty list remove nothing; the second complete list removes the clipping and writes the recovery line (text, note, ids), with nothing sent. A list cut off mid-body and a list over the 6 MiB limit remove nothing either and are logged with their own status (`http=-14`, `http=-13`). |
| h06 | The mock stores a POST and drops the reply: the create stays journaled (Creating + Attempted, pending.bin); the next sync adopts the landed copy, no second POST. |
| h07 | Another edition (all offsets shifted, quotes elsewhere): no import, no POST/PATCH/DELETE at open or exit, editionRefused in the map, `e1`, status "highlights not synced, other copy". |
| h09 | closeSync=Manual: nothing at exit (create waits in pending.bin); BOOKFUSION_SYNC in the reader sends the position, then the highlight; on Home it sends highlight-only work. |
| h10 | A highlight whose quote is not in the book: RemoteUnplaced/NotFound, counted (`u1`); on reopen no chapter pass for it; a changed updated_at makes it tried again. |
| h11 | Settings > BookFusion shows "Highlights & notes" and the row toggles it Off; a manual reader sync that imports reports "BookFusion: synced · highlights: 1"; the Home BOOKFUSION_SYNC that sends a clipping names the highlights. |
| h12 | Note editor: an imported note shows under its clipping (detail view); clipping menu > Note > keyboard edits it and leaving the book PATCHes it once; a note typed for a clipping waiting to be sent (closeSync=Manual) goes out with its POST from the Home BOOKFUSION_SYNC, whose status names the highlight. |
| h13 | A highlight map that cannot be read is never replaced: with a failed checksum (no backup) the file is kept byte for byte as `b101.map.bad` (`hl:map_set_aside`), nothing is written to BookFusion and the imports pair again in a new map; with a valid checksum but format version 2 the file stays untouched (`hl:skip:map_unreadable`, no rename, no backup rotation, nothing sent), and once it is version 1 again the note typed before is PATCHed. |
| h14 | One BookFusion highlight whose note is larger than the list parser's 24 KiB element buffer: it is kept as `RemoteUnplaced/Oversize` and left alone on BookFusion, the other highlight is imported, the list counts as complete and a new clipping is still created. |
| h15 | A list over the device's limits: 2001 highlights (the cap is 2000) and a reply over 6 MiB. `sync.log` names the outcome `list_too_large`, every search is the plain full-list request (BookFusion has no second page), nothing is created or deleted, and the create of the clipping made on the device waits in the map. |
| h16 | The book's only highlight is deleted on BookFusion (every list is empty, which counts as suspicious): four automatic opens remove nothing, the third one asks on the status line (`deleted there, sync now to remove: 1`), and a manual sync then removes the clipping after writing its recovery line; nothing is sent to BookFusion. |
| h17 | BookFusion answers 429 with `Retry-After: 600` to a create: the delivery stops at that answer (one create request for three clippings), `sync.log` has `hl:server_busy wait=600s` and the time is kept in `bookfusion-hl/busy.bin`; a second automatic open and exit inside the wait sends nothing (`skip:server_busy`); a manual sync goes out and creates all three. |
| h18 | `pending.bin` (the books with highlight work) is derived data. With a damaged list (bad checksum, no backup) the list is rebuilt from the `b<id>.map` files (`hl:pending_rebuilt:unreadable`) and the queued clipping is sent; with 70 books listed (the old limit was 64) the list is read whole and the last book's clipping is sent. |
| h19 | Reading first: five highlights arrive at open while the script turns a page every 0.7 s for 11 s. The reconcile of the list waits for the page turns to stop (its `hl:pull` line comes 5 s or more after `hl:list`) and then imports all five. |
| h20 | A book left in `pending.bin` that an automatic delivery leaves out (its map has 3 failed deliveries): Home comes to the front 3 times in one boot (File Transfer and Back, twice), the queued work is looked at once ("Home in front: unsent work is delivered" one time), no request is sent and the book keeps waiting. |

Security (`sec_scenarios.py`). The certificates are made for the run (`bfe2e.ensure_cert`): a test authority that
exists only in the work folder signs the mock's certificate, and the simulator trusts that authority alone
(`CROSSINK_SIM_BF_CA_FILE`, simulator builds only; the device trusts only the roots pinned in
`lib/BookFusionSync/BookFusionTrust.cpp`).

| id  | what is checked |
|-----|-----------------|
| x01 | Settings > BookFusion > Sign out > "Sign out": no request; `bookfusion.json` holds no token, account id or user name; `/.crosspoint/bookfusion`, `bookfusion-hl` (maps, unsent changes) and `bookfusion-recovery` (note text) are gone, a folder with a similar name stays; no error status. Screen: the confirmation, which says that positions and notes not sent yet are removed. |
| x02 | Recovery file cap: with `removed-clippings.jsonl` just under 256 KiB and an older generation present, a replaced device note (the h04 flow) starts a new file holding only that line; the previous file is kept whole as `removed-clippings.1.jsonl`, the generation before it is gone, both files are within the limit, the rotation is logged without text. |
| x03 | Certificate check. The mock presents a certificate for `www.bookfusion.com` signed by another authority: no request reaches it (open pull, highlight search, exit delivery), the log names the refusal, `sync.log` records failed connections to retry, the page read stays pending and the sign-in is kept; the same card against the trusted certificate then delivers that position with one POST. A certificate from the trusted authority for another host name is refused the same way. Sign-in against the untrusted server sends no device-code request and stores nothing (screen: "Connection Failed"). |
| x04 | Clock not set (`CROSSINK_SIM_BF_CLOCK_EPOCH=0`): one 8 s wait for the network time (cut off by the page laid out at 4 s, the next request waits for the remaining 4 s only), then every BookFusion request is refused before a connection is tried, with the reason in the log; reading goes on and the page read stays pending. With the clock set the same card delivers it. |
| x05 | Clock restored after a power-off and no time service (`CROSSINK_SIM_BF_CLOCK_RESTORED=1`): the first BookFusion request waits once, 3 s, for the network time and is then sent with the restored clock; the exit delivery does not wait again; nothing is refused or dropped. |

Highlight requests (`/api/user/highlights*`) are answered by the mock's built-in highlight store (empty unless a
scenario seeds `"highlights"` in its routes; see `mock_bookfusion.py` for faults and the store dump). The stage-1
scenarios run with "Highlights & notes" On; `run_sim()` returns only the other requests, and
`highlight_requests(base)` returns the highlight ones with their bodies.

## Prerequisites (Linux or WSL2)

- Unprivileged user namespaces, so that `unshare -rmn true` works. On Ubuntu 24.04 hosts and GitHub
  `ubuntu-24.04` runners AppArmor blocks them by default. Run
  `sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0` first. WSL2 works as is.
- `ip` (iproute2), `python3` (standard library only), `openssl`, `cc`, `cmake` and `ninja`.
- The simulator build (`.pio/build/x4-pro-simulator/program`):

      PLATFORMIO_BUILD_FLAGS="-Wno-narrowing -D__LINUX__" pio run -e x4-pro-simulator

  The build also provides `.pio/libdeps/x4-pro-simulator/QRCode`, which the QR check compiles
  against (`qr_modules.c`).
  A device build (`pio run -e x4-pro`, different build flags) makes PlatformIO wipe `.pio/build`,
  including this binary: build the simulator after it.
- `bfpos_cli` from `test/bookfusion_position`. It runs the same `lib/BookFusionPosition` code as the
  firmware, and the scenarios use it to make and decode CFIs:

      cmake -S test/bookfusion_position -B ~/build-e2e-bfpos -G Ninja
      cmake --build ~/build-e2e-bfpos --target bfpos_cli

## Running

    bash test/bookfusion_e2e/run.sh                 # CI entry: builds bfpos_cli if needed, runs everything
    python3 test/bookfusion_e2e/e2e.py              # all scenarios (about 15 minutes)
    python3 test/bookfusion_e2e/e2e.py --only s03,s06
    python3 test/bookfusion_e2e/e2e.py --only h      # the stage-2 (highlight) scenarios
    python3 test/bookfusion_e2e/e2e.py --list

The exit status is 0 when every scenario passed. The per-check evidence is printed and also
written to `$BF_E2E_WORK/results.json`.

Environment variables:

- `BF_E2E_WORK` sets the work folder (default `~/sim-e2e`).
- `BF_E2E_SIM_BIN` sets the simulator binary.
- `BF_E2E_BFPOS` sets the `bfpos_cli` path (default `~/build-e2e-bfpos/bfpos_cli`).

Each run gets a fresh folder, `$BF_E2E_WORK/<scenario>/`, containing:

- `sd/`: the simulated SD card after the run.
- `routes.json`: the mock's routes.
- `requests.jsonl`: every request the firmware sent (Authorization redacted).
- `sim.log`: firmware and simulator output.
- `shots/*.png` (and `.bmp`): screenshots.

The fixture EPUB (`fixture.epub`, built by `make_fixture_epub.py`, deterministic) and the
test certificates (`cert-v2/`: the test authority in `ca/`, the mock's certificate in `good/`, and the two
certificates that must be refused in `wrong-ca/` and `wrong-host/`) are cached in the work folder.

To run one simulator session by hand against a routes file (examples in `routes/`), use:

    unshare -rmn python3 test/bookfusion_e2e/netns_run.py --routes test/bookfusion_e2e/routes/jump-and-push.json \
        --log /tmp/req.jsonl --certdir ~/sim-e2e/cert-v2/good -- .pio/build/x4-pro-simulator/program

Set `CROSSPOINT_SIM_SD`, `CROSSPOINT_SIM_INPUT_SCRIPT` and the other variables from the simulator
README first, and `CROSSINK_SIM_BF_CA_FILE=~/sim-e2e/cert-v2/ca/ca.pem` so the simulator accepts the mock's
certificate (the folder exists after one `run.sh` run). `SDL_VIDEODRIVER=offscreen` gives a headless run.

## How it works around the simulator

The pinned simulator (`.pio/libdeps/x4-pro-simulator/simulator`) has no screen-text dump, no
`SHOT` input action and no routes-file HTTP mock. So:

- HTTP goes through the simulator's real socket and OpenSSL client
  (the `-DCROSSPOINT_SIM_USE_SDK_HTTP=1` build flag of `env:x4-pro-simulator`). BookFusion connections check the
  certificate (authority, host name, dates), so the mock's certificate is signed by the run's test authority,
  which the simulator trusts through `CROSSINK_SIM_BF_CA_FILE`. Name resolution goes through `/etc/hosts` in the
  namespace.
- Screens are captured with `CROSSPOINT_SIM_SCREENSHOTS` (`ms:path.bmp`). Text on screen is not
  machine-checked (no OCR). The QR is the exception, since it is checked module by module.
  Everything else is checked through requests, SD files and log lines.
- Sleep ends the process, and the next key relaunches it. `*_AFTER_WAKE` variables drive the
  relaunch. `state.json` with `openEpubPath` and `lastSleepFromReader` boots straight into the
  reader, the same path a wake from sleep takes.
- The firmware allows one pull per book every 20 s (host clock). Scenarios that continue from an
  earlier run's SD card wait until that window has passed (`wait_pull_rate_limit`).
- A slow device is simulated with opt-in knobs that exist only in simulator builds:
  `CROSSINK_SIMULATOR_INTERNAL_FREE` (the simulated internal heap), `CROSSINK_SIM_WIFI_HEAP_BYTES` (bytes
  held while the radio is up), `CROSSINK_SIM_LAYOUT_MS_PER_PAGE` and `CROSSINK_SIM_LAYOUT_START_MS` (layout
  delays), `CROSSINK_SIM_INSTALL_HYPH=<code>` (installs `/.crossink/hyphenation/hyph-<code>.cphyph` into
  `CROSSINK_LANGUAGE_FLASH`), `CROSSINK_SIM_BF_JUMP_KEEPS_RADIO=1` (the highlight follow-up keeps the
  radio during a jump's layout, as before the landing fix), `CROSSINK_SIMULATOR_INTERNAL_LARGEST` (the
  largest block of the simulated internal heap), `CROSSINK_SIM_BF_SESSION_PIN_BYTES` (one allocation the
  first radio session of a boot makes and never frees: PSRAM, none in the simulator) and
  `CROSSINK_SIM_BF_OLD_SESSION_POLICY=1` (that allocation stays in internal RAM, as before the session
  policy), `CROSSINK_SIM_BF_STUCK_MS` (the first request of a boot is held that long without looking at
  the cancel) and `CROSSINK_SIM_BF_JUMP_STALL_PAGES` (a jump's layout looks stalled that many pages short of
  the target). A silent restart relaunches the process with the `*_AFTER_REBOOT` schedules.
- Taps use logical 480x800 coordinates of the default theme (constants at the top of `e2e.py`).
  A layout change in Settings or Home may need them updated.

## Files

- `e2e.py`: the scenarios and their checks.
- `hl_scenarios.py`: the stage-2 scenarios (h01-h19).
- `bfhl.py`: the clipping store, highlight map, evidence, pending and recovery formats; the fingerprints and
  note hashes; the fixture text model (source codepoints and UTF-16 offsets, prefix and suffix).
- `make_fixture_hl_epub.py`: the highlight fixture (`fixture-hl.epub`: a chapter with a body `<style>` and
  `<script>`, a Cyrillic one with an emoji and a decomposed letter, one with an entity).
- `bfe2e.py`: fixtures in the firmware's own formats, the runner, and the bfpos_cli and QR helpers.
- `mock_bookfusion.py`: the HTTPS mock (route matching, response sequences, stateful positions,
  request log).
- `netns_run.py`: namespace set-up, isolation check, mock start-up and simulator run.
- `make_fixture_epub.py`: the fixture EPUB (6 chapters, `TARGETWORD` in chapter 4, paragraph 25).
- `bmp2png.py`: converts screenshots. `qr_modules.c`: the expected QR matrix.
- `routes/`: example routes files (sign-in, jump and push).
