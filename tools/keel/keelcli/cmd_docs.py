"""keel docs: `keel docs [--out <dir>] [--open]` renders the Markdown documentation (README.md,
STATE.md, docs/**/*.md and the README of tools/, benchmarks/, examples/ and products/) to a static
HTML site: one page per document, a sidebar grouped by section, a per-page table of contents and
`.md` links rewritten to the rendered pages. Pure Python (keelcli.mdrender); no theme assets to
ship. The default output directory is build/docs-site under the repository."""
import html
import os
import webbrowser
from pathlib import Path

from . import mdrender
from .common import REPO_ROOT, CliError

# (glob relative to the repository, section title); README.md becomes index.html.
SOURCES = [
    ("README.md", "Guide"),
    ("STATE.md", "Guide"),
    ("docs/*.md", "Guide"),
    ("docs/adr/*.md", "Decisions"),
    ("docs/research/*.md", "Research"),
    ("tools/README.md", "Tools"),
    ("benchmarks/README.md", "Tools"),
    ("examples/README.md", "Tools"),
    ("products/README.md", "Tools"),
]

STYLE = """
:root { --bg: #ffffff; --fg: #1d1f24; --muted: #5c6370; --line: #e2e5ea; --accent: #0b63b8; --code: #f4f5f7; --side: #f8f9fb; }
@media (prefers-color-scheme: dark) {
  :root { --bg: #15171b; --fg: #e6e8ec; --muted: #9aa1ab; --line: #2a2e35; --accent: #6db1ff; --code: #1e2127; --side: #191c21; }
}
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.55 system-ui, -apple-system, "Segoe UI", sans-serif; }
a { color: var(--accent); text-decoration: none; } a:hover { text-decoration: underline; }
.layout { display: grid; grid-template-columns: 260px minmax(0, 1fr) 220px; min-height: 100vh; }
nav.side { background: var(--side); border-right: 1px solid var(--line); padding: 1.2rem 1rem; position: sticky; top: 0; height: 100vh; overflow-y: auto; font-size: 13.5px; }
nav.side .brand { font-weight: 700; font-size: 16px; margin-bottom: 1rem; display: block; color: var(--fg); }
nav.side h4 { margin: 1rem 0 .3rem; color: var(--muted); text-transform: uppercase; font-size: 11px; letter-spacing: .06em; }
nav.side a { display: block; padding: .15rem 0; color: var(--fg); }
nav.side a.current { color: var(--accent); font-weight: 600; }
main { padding: 2rem 3rem; max-width: 960px; min-width: 0; }
aside.toc { padding: 2rem 1rem; font-size: 12.5px; position: sticky; top: 0; height: 100vh; overflow-y: auto; }
aside.toc a { display: block; color: var(--muted); padding: .1rem 0; } aside.toc a.h3 { padding-left: .8rem; }
h1, h2, h3 { line-height: 1.25; } h1 { font-size: 30px; margin-top: 0; }
h2 { font-size: 22px; margin-top: 2rem; border-bottom: 1px solid var(--line); padding-bottom: .3rem; } h3 { font-size: 17px; }
code { background: var(--code); padding: .1em .35em; border-radius: 3px; font: 13px/1.5 ui-monospace, Consolas, "Cascadia Mono", monospace; }
pre { background: var(--code); padding: .8rem 1rem; overflow-x: auto; border-radius: 6px; border: 1px solid var(--line); }
pre code { background: none; padding: 0; }
table { border-collapse: collapse; margin: 1rem 0; display: block; overflow-x: auto; max-width: 100%; }
th, td { border: 1px solid var(--line); padding: .35rem .6rem; text-align: left; vertical-align: top; }
th { background: var(--side); }
blockquote { margin: 1rem 0; padding: .2rem 1rem; border-left: 3px solid var(--accent); color: var(--muted); }
footer { margin-top: 3rem; color: var(--muted); font-size: 12px; border-top: 1px solid var(--line); padding-top: .8rem; }
@media (max-width: 1100px) { .layout { grid-template-columns: 240px minmax(0, 1fr); } aside.toc { display: none; } }
@media (max-width: 720px) { .layout { grid-template-columns: 1fr; } nav.side { position: static; height: auto; } main { padding: 1.2rem; } }
"""


class Page:
    def __init__(self, source: Path, section: str):
        self.source = source
        self.relative = source.relative_to(REPO_ROOT).as_posix()
        self.output = "index.html" if self.relative == "README.md" else self.relative[:-3] + ".html"
        self.section = section
        self.title = self.relative
        self.body = ""
        self.headings = []


def collect() -> list:
    pages, seen = [], set()
    for pattern, section in SOURCES:
        for source in sorted(REPO_ROOT.glob(pattern)):
            if source.is_file() and source not in seen:
                seen.add(source)
                pages.append(Page(source, section))
    return pages


def relative_href(from_output: str, to_output: str) -> str:
    return Path(os.path.relpath(to_output, Path(from_output).parent)).as_posix()


def make_rewriter(page: Page, by_relative: dict):
    """Rewrites a Markdown link target of `page` to the rendered page when one exists."""
    def rewrite(target: str) -> str:
        if target.startswith(("http://", "https://", "mailto:", "#")):
            return target
        path, _, anchor = target.partition("#")
        if not path.endswith(".md"):
            return target
        resolved = (page.source.parent / path).resolve()
        try:
            key = resolved.relative_to(REPO_ROOT.resolve()).as_posix()
        except ValueError:
            return target
        other = by_relative.get(key)
        if other is None:
            return target
        return relative_href(page.output, other.output) + ("#" + anchor if anchor else "")
    return rewrite


def sidebar(pages: list, current: Page) -> str:
    out = [f'<a class="brand" href="{relative_href(current.output, "index.html")}">Keel</a>']
    section = None
    for page in pages:
        if page.section != section:
            section = page.section
            out.append(f"<h4>{html.escape(section)}</h4>")
        cls = ' class="current"' if page is current else ""
        out.append(f'<a{cls} href="{relative_href(current.output, page.output)}">{html.escape(page.title)}</a>')
    return "\n".join(out)


def toc(page: Page) -> str:
    return "\n".join(f'<a class="h{level}" href="#{anchor}">{html.escape(text)}</a>'
                     for level, text, anchor in page.headings if level in (2, 3))


def render_site(out_dir: Path) -> list:
    pages = collect()
    if not pages:
        raise CliError("no Markdown sources found under the repository")
    by_relative = {p.relative: p for p in pages}
    for page in pages:
        text = page.source.read_text(encoding="utf-8")
        page.body, page.headings = mdrender.render(text, make_rewriter(page, by_relative))
        page.title = next((heading for level, heading, _ in page.headings if level == 1), page.source.stem)
    for page in pages:
        document = "\n".join([
            "<!doctype html>", '<html lang="en"><head><meta charset="utf-8">',
            '<meta name="viewport" content="width=device-width, initial-scale=1">',
            f"<title>{html.escape(page.title)} - Keel</title>", f"<style>{STYLE}</style></head><body>",
            '<div class="layout">', '<nav class="side">', sidebar(pages, page), "</nav>",
            "<main>", page.body,
            f"<footer>Source: <code>{html.escape(page.relative)}</code>, rendered by <code>keel docs</code></footer>",
            "</main>", '<aside class="toc">', toc(page), "</aside>", "</div></body></html>", ""])
        target = out_dir / page.output
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(document, encoding="utf-8", newline="\n")
    return pages


def configure(parser, add_common):
    parser.add_argument("--out", default=str(REPO_ROOT / "build" / "docs-site"), help="output directory")
    parser.add_argument("--open", action="store_true", help="open the rendered site in the browser")


def run(args):
    out_dir = Path(args.out)
    pages = render_site(out_dir)
    print(f"docs: {len(pages)} pages under {out_dir}")
    if args.open:
        webbrowser.open((out_dir / "index.html").resolve().as_uri())
    return 0
