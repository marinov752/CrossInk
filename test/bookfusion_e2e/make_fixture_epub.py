#!/usr/bin/env python3
"""Writes the deterministic EPUB used by the BookFusion simulator scenarios.

  make_fixture_epub.py OUT.epub [--title TITLE] [--author AUTHOR]

Spine: title page + 6 chapters (itemref ordinals 0..6). Each chapter has an
<h1> and 40 paragraphs; every paragraph starts with a marker "Para C.P" so a
screenshot shows where the reader is, and chapter 4 paragraph 25 carries the
unique word TARGETWORD (the CFI the scenarios jump to). The text is generated
from a fixed word list, so the file is byte-identical on every run.
"""
import argparse
import random
import zipfile

WORDS = (
    "amber anchor apple arch atlas autumn badge basil beacon birch bramble breeze brook candle canvas cedar "
    "chalk cinder clover cobalt comet copper coral crane crimson dawn delta dune ember fable falcon fern "
    "fjord flint forest garnet glacier granite harbor hazel heron hollow indigo island ivory jasper juniper "
    "kestrel lagoon lantern laurel lilac linen maple marble meadow mesa mint moss nectar nimbus oak ochre "
    "onyx orchard otter pebble pepper pine plume prairie quartz quill raven reef ridge river rowan saffron "
    "sage shale sierra slate sparrow spruce summit swallow tangle thistle timber topaz tundra umber valley "
    "velvet violet walnut willow wren yarrow zephyr"
).split()

CHAPTERS = 6
PARAGRAPHS = 40
WORDS_PER_PARAGRAPH = 60
TARGET = (4, 25)  # chapter, paragraph (1-based)
TARGET_WORD = "TARGETWORD"


def paragraph_text(rng, chapter, para):
    words = [rng.choice(WORDS) for _ in range(WORDS_PER_PARAGRAPH)]
    if (chapter, para) == TARGET:
        words[10] = TARGET_WORD
    return "Para %d.%d: %s." % (chapter, para, " ".join(words))


def chapter_xhtml(rng, chapter):
    paras = "\n".join("<p>%s</p>" % paragraph_text(rng, chapter, p) for p in range(1, PARAGRAPHS + 1))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">\n'
        "<head><title>Chapter %d</title></head>\n"
        '<body>\n<h1 id="ch%d">Chapter %d</h1>\n%s\n</body>\n</html>\n' % (chapter, chapter, chapter, paras)
    )


def title_xhtml(title, author):
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml">\n<head><title>%s</title></head>\n'
        "<body>\n<h1>%s</h1>\n<p>%s</p>\n</body>\n</html>\n" % (title, title, author)
    )


def nav_xhtml():
    items = "\n".join('<li><a href="ch%d.xhtml">Chapter %d</a></li>' % (c, c) for c in range(1, CHAPTERS + 1))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">\n'
        "<head><title>Contents</title></head>\n<body>\n"
        '<nav epub:type="toc" id="toc"><h1>Contents</h1><ol>\n%s\n</ol></nav>\n</body>\n</html>\n' % items
    )


def ncx(title):
    points = "\n".join(
        '<navPoint id="np%d" playOrder="%d"><navLabel><text>Chapter %d</text></navLabel>'
        '<content src="ch%d.xhtml"/></navPoint>' % (c, c, c, c)
        for c in range(1, CHAPTERS + 1)
    )
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">\n'
        '<head><meta name="dtb:uid" content="urn:uuid:6d1f5c2e-bf00-4e2e-9a11-000000000e2e"/></head>\n'
        "<docTitle><text>%s</text></docTitle>\n<navMap>\n%s\n</navMap>\n</ncx>\n" % (title, points)
    )


def opf(title, author):
    manifest = ['<item id="titlepage" href="title.xhtml" media-type="application/xhtml+xml"/>',
                '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
                '<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>']
    spine = ['<itemref idref="titlepage"/>']
    for c in range(1, CHAPTERS + 1):
        manifest.append('<item id="ch%d" href="ch%d.xhtml" media-type="application/xhtml+xml"/>' % (c, c))
        spine.append('<itemref idref="ch%d"/>' % c)
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">\n'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">\n'
        '<dc:identifier id="uid">urn:uuid:6d1f5c2e-bf00-4e2e-9a11-000000000e2e</dc:identifier>\n'
        "<dc:title>%s</dc:title>\n<dc:creator>%s</dc:creator>\n<dc:language>en</dc:language>\n"
        '<meta property="dcterms:modified">2026-12-17T00:00:00Z</meta>\n</metadata>\n'
        "<manifest>\n%s\n</manifest>\n"
        '<spine toc="ncx">\n%s\n</spine>\n</package>\n' % (title, author, "\n".join(manifest), "\n".join(spine))
    )


CONTAINER = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">\n'
    '<rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>\n'
    "</container>\n"
)


def write(path, title, author):
    rng = random.Random(20261217)
    fixed = (2026, 12, 17, 0, 0, 0)

    def add(zf, name, data, compress=zipfile.ZIP_DEFLATED):
        info = zipfile.ZipInfo(name, date_time=fixed)
        info.compress_type = compress
        zf.writestr(info, data)

    with zipfile.ZipFile(path, "w") as zf:
        add(zf, "mimetype", "application/epub+zip", zipfile.ZIP_STORED)
        add(zf, "META-INF/container.xml", CONTAINER)
        add(zf, "OEBPS/content.opf", opf(title, author))
        add(zf, "OEBPS/toc.ncx", ncx(title))
        add(zf, "OEBPS/nav.xhtml", nav_xhtml())
        add(zf, "OEBPS/title.xhtml", title_xhtml(title, author))
        for c in range(1, CHAPTERS + 1):
            add(zf, "OEBPS/ch%d.xhtml" % c, chapter_xhtml(rng, c))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--title", default="BookFusion E2E Fixture")
    ap.add_argument("--author", default="CrossInk Tests")
    args = ap.parse_args()
    write(args.out, args.title, args.author)


if __name__ == "__main__":
    main()
