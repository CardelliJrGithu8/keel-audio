"""A small Markdown renderer for the documentation site (no third-party dependency).

Handles what the Keel documents use: ATX headings, paragraphs, fenced code blocks, tables,
bullet and numbered lists (nested by indentation), block quotes, horizontal rules, inline code,
bold, italic, links and images. Anything else passes through as text.
"""
import html
import re

_INLINE_CODE = re.compile(r"`([^`]+)`")
_BOLD = re.compile(r"\*\*(.+?)\*\*")
_ITALIC = re.compile(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])")
_LINK = re.compile(r"\[([^\]]+)\]\(([^)\s]+)\)")
_IMAGE = re.compile(r"!\[([^\]]*)\]\(([^)\s]+)\)")
_HEADING = re.compile(r"^(#{1,6})\s+(.*?)\s*#*\s*$")
_LIST_ITEM = re.compile(r"^(\s*)([-*+]|\d+[.)])\s+(.*)$")
_TABLE_SEPARATOR = re.compile(r"^\s*\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?\s*$")


def slug(text: str) -> str:
    text = re.sub(r"[`*_]", "", text)
    text = re.sub(r"[^\w\s-]", "", text).strip().lower()
    return re.sub(r"[\s]+", "-", text) or "section"


def inline(text: str, link_rewrite=None) -> str:
    """Escapes HTML, then applies the inline rules; code spans are protected first."""
    parts = []
    last = 0
    for match in _INLINE_CODE.finditer(text):
        parts.append(("text", text[last:match.start()]))
        parts.append(("code", match.group(1)))
        last = match.end()
    parts.append(("text", text[last:]))
    out = []
    for kind, value in parts:
        if kind == "code":
            out.append(f"<code>{html.escape(value)}</code>")
            continue
        escaped = html.escape(value, quote=False)

        def image(m):
            return f'<img src="{html.escape(m.group(2))}" alt="{m.group(1)}">'

        def link(m):
            target = m.group(2)
            if link_rewrite is not None:
                target = link_rewrite(target)
            return f'<a href="{html.escape(target)}">{m.group(1)}</a>'

        escaped = _IMAGE.sub(image, escaped)
        escaped = _LINK.sub(link, escaped)
        escaped = _BOLD.sub(r"<strong>\1</strong>", escaped)
        escaped = _ITALIC.sub(r"<em>\1</em>", escaped)
        out.append(escaped)
    return "".join(out)


def _table(lines, link_rewrite):
    def cells(line):
        line = line.strip()
        if line.startswith("|"):
            line = line[1:]
        if line.endswith("|"):
            line = line[:-1]
        return [c.strip() for c in _split_cells(line)]

    header = cells(lines[0])
    rows = [cells(l) for l in lines[2:]]
    out = ["<table>", "<thead><tr>" + "".join(f"<th>{inline(c, link_rewrite)}</th>" for c in header) + "</tr></thead>", "<tbody>"]
    for row in rows:
        out.append("<tr>" + "".join(f"<td>{inline(c, link_rewrite)}</td>" for c in row) + "</tr>")
    out.append("</tbody></table>")
    return "\n".join(out)


def _split_cells(line):
    """Splits on | outside code spans."""
    cells, current, in_code = [], [], False
    for ch in line:
        if ch == "`":
            in_code = not in_code
        if ch == "|" and not in_code:
            cells.append("".join(current))
            current = []
        else:
            current.append(ch)
    cells.append("".join(current))
    return cells


def render(markdown: str, link_rewrite=None):
    """Returns (html_body, headings) where headings is a list of (level, text, slug)."""
    lines = markdown.replace("\r\n", "\n").split("\n")
    out = []
    headings = []
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        stripped = line.strip()
        if not stripped:
            i += 1
            continue
        if stripped.startswith("```"):
            language = stripped[3:].strip()
            code = []
            i += 1
            while i < n and not lines[i].strip().startswith("```"):
                code.append(lines[i])
                i += 1
            i += 1
            cls = f' class="language-{html.escape(language)}"' if language else ""
            out.append(f"<pre><code{cls}>{html.escape(chr(10).join(code))}</code></pre>")
            continue
        heading = _HEADING.match(line)
        if heading:
            level = len(heading.group(1))
            text = heading.group(2)
            anchor = slug(text)
            headings.append((level, text, anchor))
            out.append(f'<h{level} id="{anchor}">{inline(text, link_rewrite)}</h{level}>')
            i += 1
            continue
        if re.match(r"^\s*([-*_])(\s*\1){2,}\s*$", line):
            out.append("<hr>")
            i += 1
            continue
        if stripped.startswith("|") and i + 1 < n and _TABLE_SEPARATOR.match(lines[i + 1]):
            block = [line]
            i += 1
            while i < n and lines[i].strip().startswith("|"):
                block.append(lines[i])
                i += 1
            out.append(_table(block, link_rewrite))
            continue
        if stripped.startswith(">"):
            quote = []
            while i < n and lines[i].strip().startswith(">"):
                quote.append(lines[i].strip()[1:].strip())
                i += 1
            body, _ = render("\n".join(quote), link_rewrite)
            out.append(f"<blockquote>{body}</blockquote>")
            continue
        if _LIST_ITEM.match(line):
            out.append(_render_list(lines, i, link_rewrite))
            # advance past the list
            while i < n and (_LIST_ITEM.match(lines[i]) or (lines[i].strip() and lines[i].startswith("  ")) or
                             (not lines[i].strip() and i + 1 < n and _LIST_ITEM.match(lines[i + 1]))):
                i += 1
            continue
        paragraph = [stripped]
        i += 1
        while i < n and lines[i].strip() and not _HEADING.match(lines[i]) and not lines[i].strip().startswith("```") \
                and not _LIST_ITEM.match(lines[i]) and not lines[i].strip().startswith("|") and not lines[i].strip().startswith(">"):
            paragraph.append(lines[i].strip())
            i += 1
        out.append(f"<p>{inline(' '.join(paragraph), link_rewrite)}</p>")
    return "\n".join(out), headings


def _render_list(lines, start, link_rewrite):
    """Renders the list starting at `start` (nested by indentation); returns HTML."""
    items = []  # (indent, ordered, text)
    i = start
    n = len(lines)
    while i < n:
        match = _LIST_ITEM.match(lines[i])
        if match:
            indent = len(match.group(1).replace("\t", "    "))
            ordered = match.group(2)[0].isdigit()
            items.append([indent, ordered, match.group(3)])
            i += 1
        elif lines[i].strip() and lines[i].startswith("  ") and items:
            items[-1][2] += " " + lines[i].strip()  # continuation line
            i += 1
        elif not lines[i].strip() and i + 1 < n and _LIST_ITEM.match(lines[i + 1]):
            i += 1
        else:
            break
    out = []
    stack = []  # (indent, tag)
    for indent, ordered, text in items:
        tag = "ol" if ordered else "ul"
        while stack and indent < stack[-1][0]:
            out.append(f"</li></{stack.pop()[1]}>")
        if not stack or indent > stack[-1][0]:
            out.append(f"<{tag}>")
            stack.append((indent, tag))
        else:
            out.append("</li>")
        out.append(f"<li>{inline(text, link_rewrite)}")
    while stack:
        out.append(f"</li></{stack.pop()[1]}>")
    return "".join(out)
