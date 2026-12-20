#!/usr/bin/env python3
"""Writes the deterministic EPUB of the stage-2 (highlights) scenarios.

  make_fixture_hl_epub.py OUT.epub

A separate book, so the stage-1 fixture (and its percentages) stays as it is. Every text is invented.
Spine: title page + 4 chapters (itemref ordinals 0..4).
  ch1: plain paragraphs (the position the open pull lands on).
  ch2: <style> at the start of <body> and a <script> between paragraphs: BookFusion counts their text in
       its UTF-16 offsets, CrossInk does not (fw != u16 after them).
  ch3: Cyrillic, with an emoji (2 UTF-16 units) and a decomposed Yo (U+0415 U+0308) before the highlight.
  ch4: an &amp; entity before the highlight that carries a note.
"""
import os
import random
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_fixture_epub as base  # noqa: E402

TITLE = "BookFusion Highlights Fixture"
AUTHOR = "CrossInk Tests"
CHAPTER_TITLES = ["Plain", "Styled", "Cyrillic", "Entity"]

RNG = random.Random(20261218)
CYRILLIC_WORDS = ("берег ветер дорога зима камень лес луг мост небо озеро поле река сад снег солнце туман "
                  "утро холм вечер дождь звезда огонь остров пристань тропа").split()


def filler(words=36):
    """Deterministic filler from a word list: every paragraph differs, so a short passage is unique."""
    return " ".join(RNG.choice(base.WORDS) for _ in range(words)) + "."


def filler_ru(words=30):
    return " ".join(RNG.choice(CYRILLIC_WORDS) for _ in range(words)) + "."

CH2_STYLE = "p.lead { font-style: italic; } span.mark { color: #333333; }"
CH2_SCRIPT = 'var hiddenCounter = "script text that BookFusion counts";'
CH2_QUOTE = "The lighthouse keeper logged seventeen lanterns before dawn"

CH3_INTRO = "Пролог \U0001F30A: Ёжик вышел к реке и долго слушал воду."
CH3_QUOTE = "Старый паромщик знал все мели этой холодной реки"

CH4_INTRO = "Salt &amp; pepper were rationed on the long crossing."
CH4_QUOTE = "Every evening the navigator drew a new chart from memory"


def para(n, text):
    return "<p>Para %s: %s</p>" % (n, text)


def chapter(c, body):
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">\n'
        "<head><title>%s</title><style>p { margin: 0; }</style></head>\n"
        "<body>\n%s\n</body>\n</html>\n" % (CHAPTER_TITLES[c - 1], body)
    )


def ch1():
    rows = ['<h1 id="ch1">Plain</h1>'] + [para("1.%d" % p, filler(90)) for p in range(1, 13)]
    return chapter(1, "\n".join(rows))


def ch2():
    rows = ["<style>%s</style>" % CH2_STYLE, '<h1 id="ch2">Styled</h1>']
    for p in range(1, 9):
        if p == 4:
            rows.append("<script>%s</script>" % CH2_SCRIPT)
        if p == 5:
            rows.append('<p class="lead">Para 2.5: Before the storm. %s, and then he slept. %s</p>' % (
                CH2_QUOTE, filler()))
        else:
            rows.append(para("2.%d" % p, filler(60)))
    return chapter(2, "\n".join(rows))


def ch3():
    rows = ['<h1 id="ch3">Кириллица</h1>', "<p>%s</p>" % CH3_INTRO]
    for p in range(1, 7):
        if p == 4:
            rows.append("<p>Абзац 3.4: Под вечер. %s, говорили люди. %s</p>" % (CH3_QUOTE, filler_ru()))
        else:
            rows.append("<p>Абзац 3.%d: %s</p>" % (p, filler_ru(50)))
    return chapter(3, "\n".join(rows))


def ch4():
    rows = ['<h1 id="ch4">Entity</h1>', "<p>%s</p>" % CH4_INTRO]
    for p in range(1, 7):
        if p == 3:
            rows.append("<p>Para 4.3: At sea. %s, and kept it dry. %s</p>" % (CH4_QUOTE, filler()))
        else:
            rows.append(para("4.%d" % p, filler(60)))
    return chapter(4, "\n".join(rows))


def nav_xhtml():
    items = "\n".join('<li><a href="ch%d.xhtml">%s</a></li>' % (c, t) for c, t in enumerate(CHAPTER_TITLES, 1))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE html>\n'
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">\n'
        "<head><title>Contents</title></head>\n<body>\n"
        '<nav epub:type="toc" id="toc"><h1>Contents</h1><ol>\n%s\n</ol></nav>\n</body>\n</html>\n' % items
    )


def ncx():
    points = "\n".join(
        '<navPoint id="np%d" playOrder="%d"><navLabel><text>%s</text></navLabel>'
        '<content src="ch%d.xhtml"/></navPoint>' % (c, c, t, c) for c, t in enumerate(CHAPTER_TITLES, 1))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">\n'
        '<head><meta name="dtb:uid" content="urn:uuid:6d1f5c2e-bf00-4e2e-9a11-00000000hl2e"/></head>\n'
        "<docTitle><text>%s</text></docTitle>\n<navMap>\n%s\n</navMap>\n</ncx>\n" % (TITLE, points)
    )


def opf():
    manifest = ['<item id="titlepage" href="title.xhtml" media-type="application/xhtml+xml"/>',
                '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
                '<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>']
    spine = ['<itemref idref="titlepage"/>']
    for c in range(1, len(CHAPTER_TITLES) + 1):
        manifest.append('<item id="ch%d" href="ch%d.xhtml" media-type="application/xhtml+xml"/>' % (c, c))
        spine.append('<itemref idref="ch%d"/>' % c)
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">\n'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">\n'
        '<dc:identifier id="uid">urn:uuid:6d1f5c2e-bf00-4e2e-9a11-00000000hl2e</dc:identifier>\n'
        "<dc:title>%s</dc:title>\n<dc:creator>%s</dc:creator>\n<dc:language>en</dc:language>\n"
        '<meta property="dcterms:modified">2026-12-17T00:00:00Z</meta>\n</metadata>\n'
        "<manifest>\n%s\n</manifest>\n"
        '<spine toc="ncx">\n%s\n</spine>\n</package>\n' % (TITLE, AUTHOR, "\n".join(manifest), "\n".join(spine))
    )


def write(path):
    RNG.seed(20261218)
    fixed = (2026, 12, 17, 0, 0, 0)

    def add(zf, name, data, compress=zipfile.ZIP_DEFLATED):
        info = zipfile.ZipInfo(name, date_time=fixed)
        info.compress_type = compress
        zf.writestr(info, data)

    with zipfile.ZipFile(path, "w") as zf:
        add(zf, "mimetype", "application/epub+zip", zipfile.ZIP_STORED)
        add(zf, "META-INF/container.xml", base.CONTAINER)
        add(zf, "OEBPS/content.opf", opf())
        add(zf, "OEBPS/toc.ncx", ncx())
        add(zf, "OEBPS/nav.xhtml", nav_xhtml())
        add(zf, "OEBPS/title.xhtml", base.title_xhtml(TITLE, AUTHOR))
        for c, make in enumerate((ch1, ch2, ch3, ch4), 1):
            add(zf, "OEBPS/ch%d.xhtml" % c, make())


if __name__ == "__main__":
    write(sys.argv[1])
