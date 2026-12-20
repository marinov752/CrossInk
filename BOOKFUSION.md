# CrossInk with BookFusion sync (Xteink X4 Pro)

This fork of [CrossInk](https://github.com/uxjulia/CrossInk) adds native
[BookFusion](https://www.bookfusion.com/) sync to the Xteink X4 Pro build:

- Reading position: pulled from BookFusion when a book opens or the reader wakes, sent when it
  closes or sleeps. Positions use the same EPUB CFI as the BookFusion apps.
- Highlights and notes, both ways.
- Sign in on the device with a code or QR code. No extra server.

Only the X4 Pro firmware has these changes; every other device builds exactly as upstream
(`CROSSINK_BOOKFUSION`). Details and history: [CHANGELOG.bookfusion.md](CHANGELOG.bookfusion.md).

## Install and update

Releases of this repository carry `firmware-x4-pro-v<version>.bin`. Install the first one from the SD
card (Settings > System > SD Card Firmware Update). From then on the reader finds new releases of
this repository under Settings > System > Check for Updates.

Do not install X3/X4 or other device builds from here: there are none.

## Making a release

Actions > "BookFusion X4 Pro release" > Run workflow. It runs the BookFusion tests, builds the
X4 Pro firmware and publishes it as the latest release, numbered `<CrossInk version>.<build>`
(for example v2.0.0.1).

To move to a new CrossInk release, merge its tag into this branch first, then run the workflow.
