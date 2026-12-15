#!/usr/bin/env python3
"""Turns ProRef's legal texts into the files its installers show and carry, without changing a word.

    python3 tools/render-legal.py <output folder>

From legal/EULA.md, legal/PRIVACY.md and THIRD_PARTY_NOTICES.md it writes:

    EULA.rtf, PRIVACY.rtf           the Windows installer's pages (Inno Setup shows .rtf or .txt)
    EULA.html, PRIVACY.html         the macOS installer's pages, and copies to read in a browser
    THIRD_PARTY_NOTICES.html        a copy to read in a browser

Headings come out bold and larger, "- " items as bullets, **text** in bold. Only the Markdown these
files use is understood (headings #, ## and ###; paragraphs; "- " bullets; **bold**; `code`; ``` blocks):
anything else stops the script with an error instead of being shown wrongly. Once the files are written,
the words are read back out of each one and compared with the source's; any difference is an error.

Python 3.8 or later, standard library only.
"""

import html
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

# (source, output name, formats)
DOCUMENTS = [
    ("legal/EULA.md", "EULA", ("html", "rtf")),
    ("legal/PRIVACY.md", "PRIVACY", ("html", "rtf")),
    ("THIRD_PARTY_NOTICES.md", "THIRD_PARTY_NOTICES", ("html",)),
]


class Unsupported(Exception):
    pass


# ---------------------------------------------------------------------------------------------------
# Markdown, the small part of it these files use
# ---------------------------------------------------------------------------------------------------

def parse(text, name):
    """Blocks: ("heading", level, text), ("paragraph", text), ("bullets", [text]), ("code", [line])."""
    blocks = []
    paragraph = []
    bullets = None
    code = None

    def flush():
        nonlocal paragraph, bullets
        if paragraph:
            blocks.append(("paragraph", " ".join(paragraph)))
            paragraph = []
        if bullets is not None:
            blocks.append(("bullets", bullets))
            bullets = None

    for number, line in enumerate(text.split("\n"), 1):
        where = "%s, line %d" % (name, number)

        if code is not None:
            if line.strip() == "```":
                blocks.append(("code", code))
                code = None
            else:
                code.append(line)
            continue

        stripped = line.strip()
        if not stripped:
            flush()
            continue

        if line.startswith("```"):
            flush()
            if line not in ("```", "```text"):
                raise Unsupported("%s: only ``` or ```text code blocks are understood" % where)
            code = []
            continue

        heading = re.match(r"(#{1,3}) (\S.*)$", line)
        if heading:
            flush()
            blocks.append(("heading", len(heading.group(1)), check_inline(heading.group(2).strip(), where)))
            continue

        if line.startswith("- "):
            if paragraph:                       # a list may follow a paragraph line directly
                blocks.append(("paragraph", " ".join(paragraph)))
                paragraph = []
            if bullets is None:
                bullets = []
            bullets.append(check_inline(line[2:].strip(), where))
            continue

        if (line[0] in " \t" or re.match(r"(#|\*(?!\*)|[+>|<]|\d+[.)] |[-*_=]{3,}\s*$)", line)):
            raise Unsupported("%s: this Markdown is not understood: %r" % (where, line))
        if bullets is not None:
            raise Unsupported("%s: a bullet continued on the next line is not understood" % where)
        paragraph.append(check_inline(stripped, where))

    if code is not None:
        raise Unsupported("%s: a ``` block is not closed" % name)
    flush()
    return blocks


def check_inline(text, where):
    if "\\" in text or re.search(r"\]\(|!\[|<[A-Za-z/!]|(?<![\w`])_[^_\s][^_]*_(?![\w])", text):
        raise Unsupported("%s: this Markdown is not understood: %r" % (where, text))
    spans(text, where)
    return text


def spans(text, where="text"):
    """The text as (style, text) pieces, style "", "b" (bold) or "code"."""
    pieces = []
    parts = text.split("`")
    if len(parts) % 2 == 0:
        raise Unsupported("%s: a ` is not closed: %r" % (where, text))
    for index, part in enumerate(parts):
        if index % 2 == 1:
            pieces.append(("code", part))
            continue
        bold = part.split("**")
        if len(bold) % 2 == 0:
            raise Unsupported("%s: a ** is not closed: %r" % (where, text))
        for b, piece in enumerate(bold):
            if "*" in piece:
                raise Unsupported("%s: a single * is not understood: %r" % (where, text))
            if piece:
                pieces.append(("b" if b % 2 == 1 else "", piece))
    return pieces


def plain_words(blocks):
    """Every word of the text, in order, without the Markdown around it."""
    words = []
    for block in blocks:
        if block[0] == "code":
            items = block[1]
        else:
            items = [block[2]] if block[0] == "heading" else ([block[1]] if block[0] == "paragraph" else block[1])
            items = ["".join(piece for _, piece in spans(item)) for item in items]
        for item in items:
            words.extend(item.split())
    return words


# ---------------------------------------------------------------------------------------------------
# HTML
# ---------------------------------------------------------------------------------------------------

STYLE = """\
:root { color-scheme: light dark; }
html, body { background: #ffffff; color: #1d1d1f; }
body { margin: 0 auto; max-width: 48em; padding: 16px 20px 28px;
       font: 13px/1.5 -apple-system, BlinkMacSystemFont, "Segoe UI", "Helvetica Neue", Helvetica, Arial, sans-serif; }
h1 { font-size: 1.55em; line-height: 1.25; margin: 0.3em 0 0.8em; }
h2 { font-size: 1.2em; margin: 1.4em 0 0.4em; }
h3 { font-size: 1.05em; margin: 1.2em 0 0.3em; }
p { margin: 0 0 0.75em; }
ul { margin: 0 0 0.9em; padding-left: 1.5em; }
p + ul { margin-top: -0.45em; }
li { margin: 0.25em 0; }
code, pre { font-family: ui-monospace, Menlo, Consolas, monospace; font-size: 0.85em; }
pre { white-space: pre-wrap; overflow-wrap: anywhere; margin: 0 0 1em; padding: 10px 12px;
      border-radius: 6px; background: #f3f3f5; }
@media (prefers-color-scheme: dark) {
  html, body { background: #1e1e1e; color: #ececf0; }
  pre { background: #2b2b2e; }
}
"""


def html_inline(text):
    out = []
    for style, piece in spans(text):
        piece = html.escape(piece, quote=False)
        if style == "b":
            out.append("<strong>%s</strong>" % piece)
        elif style == "code":
            out.append("<code>%s</code>" % piece)
        else:
            out.append(piece)
    return "".join(out)


def to_html(blocks):
    title = next((b[2] for b in blocks if b[0] == "heading"), "")
    body = []
    for block in blocks:
        if block[0] == "heading":
            body.append("<h%d>%s</h%d>" % (block[1], html_inline(block[2]), block[1]))
        elif block[0] == "paragraph":
            body.append("<p>%s</p>" % html_inline(block[1]))
        elif block[0] == "bullets":
            body.append("<ul>\n%s\n</ul>" % "\n".join("<li>%s</li>" % html_inline(i) for i in block[1]))
        else:
            body.append("<pre>%s</pre>" % html.escape("\n".join(block[1]), quote=False))
    return ("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
            "<title>%s</title>\n<style>\n%s</style>\n</head>\n<body>\n%s\n</body>\n</html>\n"
            % (html.escape("".join(p for _, p in spans(title)), quote=False), STYLE, "\n".join(body)))


def html_words(document):
    body = document.split("<body>", 1)[1].split("</body>", 1)[0]
    body = re.sub(r"</?(strong|code)>", "", body)           # inside a line: no break between words
    return html.unescape(re.sub(r"<[^>]+>", " ", body)).split()


# ---------------------------------------------------------------------------------------------------
# RTF (for Inno Setup's licence and information pages)
# ---------------------------------------------------------------------------------------------------

BODY_SIZE = 18                          # half-points: 9 pt, the size of the wizard's own text
HEADING_SIZES = {1: 26, 2: 21, 3: 19}


def rtf_escape(text):
    out = []
    for ch in text:
        code = ord(ch)
        if ch in "\\{}":
            out.append("\\" + ch)
        elif ch == "\t":
            out.append("\\tab ")
        elif 32 <= code < 127:
            out.append(ch)
        elif code < 32:
            raise Unsupported("control character %r in the text" % ch)
        else:
            encoded = ch.encode("utf-16-le")
            for i in range(0, len(encoded), 2):
                unit = int.from_bytes(encoded[i:i + 2], "little")
                out.append("\\u%d?" % (unit - 65536 if unit > 32767 else unit))
    return "".join(out)


def rtf_inline(text):
    out = []
    for style, piece in spans(text):
        if style == "b":
            out.append("{\\b %s}" % rtf_escape(piece))
        elif style == "code":
            out.append("{\\f1 %s}" % rtf_escape(piece))
        else:
            out.append(rtf_escape(piece))
    return "".join(out)


def to_rtf(blocks):
    lines = ["{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1",
             "{\\fonttbl{\\f0\\fswiss\\fcharset0 Segoe UI;}{\\f1\\fmodern\\fcharset0 Consolas;}}",
             "\\viewkind4"]
    plain = "\\pard\\plain\\f0\\fs%d" % BODY_SIZE
    for index, block in enumerate(blocks):
        if block[0] == "heading":
            before = 0 if index == 0 else (240 if block[1] == 2 else 180)
            lines.append("\\pard\\plain\\f0\\fs%d\\b\\sb%d\\sa100\\keepn %s\\par"
                         % (HEADING_SIZES[block[1]], before, rtf_inline(block[2])))
        elif block[0] == "paragraph":
            lead_in = index + 1 < len(blocks) and blocks[index + 1][0] == "bullets"
            lines.append("%s\\sa%d %s\\par" % (plain, 50 if lead_in else 120, rtf_inline(block[1])))
        elif block[0] == "bullets":
            for number, item in enumerate(block[1]):
                after = 120 if number == len(block[1]) - 1 else 50
                lines.append("%s\\fi-220\\li440\\tx440\\sa%d \\bullet\\tab %s\\par" % (plain, after, rtf_inline(item)))
        else:
            lines.append("\\pard\\plain\\f1\\fs16\\sa120 %s\\par" % "\\line ".join(rtf_escape(l) for l in block[1]))
    lines.append("}")
    return "\n".join(lines) + "\n"


def rtf_words(document):
    text = document
    text = re.sub(r"\{\\fonttbl(\{[^{}]*\})*\}", " ", text)
    out = []
    i = 0
    while i < len(text):
        ch = text[i]
        if ch == "\\":
            nxt = text[i + 1]
            if nxt in "\\{}":
                out.append(nxt)
                i += 2
                continue
            m = re.match(r"\\([a-z]+)(-?\d+)? ?", text[i:])
            if not m:
                raise Unsupported("unexpected RTF at %d" % i)
            word, arg = m.group(1), m.group(2)
            i += m.end()
            if word == "u":
                unit = int(arg) % 65536
                out.append(chr(unit))
                if text[i] == "?":
                    i += 1
            elif word in ("par", "line", "tab"):
                out.append(" ")
            continue
        if ch in "{}\n":
            i += 1
            continue
        out.append(ch)
        i += 1
    joined = "".join(out).encode("utf-16-le", "surrogatepass").decode("utf-16-le")
    return joined.split()


# ---------------------------------------------------------------------------------------------------

def main(argv):
    if len(argv) != 2:
        print(__doc__.strip().split("\n\n")[1], file=sys.stderr)
        return 2
    out_dir = pathlib.Path(argv[1])
    out_dir.mkdir(parents=True, exist_ok=True)

    for source, name, formats in DOCUMENTS:
        path = ROOT / source
        with open(path, encoding="utf-8") as f:     # any line endings
            text = f.read()
        if text.startswith("\ufeff"):
            text = text[1:]
        try:
            blocks = parse(text, source)
        except Unsupported as error:
            print("render-legal: %s" % error, file=sys.stderr)
            return 1
        expected = plain_words(blocks)

        for kind in formats:
            document = to_html(blocks) if kind == "html" else to_rtf(blocks)
            target = out_dir / ("%s.%s" % (name, kind))
            with open(target, "w", encoding="ascii" if kind == "rtf" else "utf-8", newline="\n") as f:
                f.write(document)

            with open(target, encoding="ascii" if kind == "rtf" else "utf-8") as f:
                written = f.read()
            got = html_words(written) if kind == "html" else rtf_words(written)
            if got != expected:
                at = next((i for i, (a, b) in enumerate(zip(got, expected)) if a != b), min(len(got), len(expected)))
                print("render-legal: the words of %s differ from %s at word %d: %r instead of %r"
                      % (target.name, source, at, got[at:at + 8], expected[at:at + 8]), file=sys.stderr)
                return 1
            print("%s -> %s (%d words, unchanged)" % (source, target, len(expected)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
