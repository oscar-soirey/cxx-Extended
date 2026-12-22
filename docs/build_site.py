#!/usr/bin/env python3
"""Writes the documentation into the website, docs/index.html.

    python3 docs/build_site.py           update the page
    python3 docs/build_site.py --check   fail when it is out of date

The Markdown files below are converted and placed between the markers
<!-- nav --> and <!-- content --> of index.html; the rest of the page (style,
downloads, scripts) is edited there directly. Only the Markdown used by these
files is supported: headings, paragraphs, lists, tables, quotes, code, links,
**bold** and `code`.
"""
import html
import pathlib
import re
import sys

DOCS = pathlib.Path(__file__).resolve().parent
PAGE = DOCS / "index.html"
FILES = ["cli.md", "migration.md", "features.md", "specification.md", "stdlib.md", "CXXE_LANGUAGE_SERVER.md"]


def slug(title):
    return re.sub(r"[^\w -]", "", title.replace("`", "").lower()).strip().replace(" ", "-")


class Site:
    def __init__(self):
        self.texts = {name: (DOCS / name).read_text(encoding="utf-8") for name in FILES}
        self.ids = {}  # (file, anchor as on GitHub) -> id in the page
        used = {"introduction", "download"}
        for name, text in self.texts.items():
            for level, title in self.headings(text):
                anchor = slug(title)
                unique = anchor if anchor not in used else f"{slug(name[:-3])}-{anchor}"
                assert unique not in used, f"{name}: two sections are called '{title}'"
                used.add(unique)
                self.ids[name, anchor] = unique
                if level == 1:
                    self.ids[name, ""] = unique

    @staticmethod
    def headings(text):
        without_code = re.sub(r"^```.*?^```", "", text, flags=re.M | re.S)
        return [(len(marks), title) for marks, title in re.findall(r"^(#+) (.*)", without_code, re.M)]

    def link(self, name, target):
        if target.startswith("http"):
            return target
        file, _, anchor = target.partition("#")
        key = (file or name, anchor)
        if key not in self.ids:
            sys.exit(f"docs/{name}: broken link '{target}'")
        return "#" + self.ids[key]

    def inline(self, name, text):
        codes = []

        def keep(match):
            codes.append(f"<code>{html.escape(match[1], quote=False)}</code>")
            return f"\0{len(codes) - 1}\0"

        text = html.escape(re.sub(r"`([^`]+)`", keep, text), quote=False)
        text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", lambda m: f'<a href="{self.link(name, m[2])}">{m[1]}</a>', text)
        text = re.sub(r"\*\*(.+?)\*\*", r"<strong>\1</strong>", text)
        return re.sub("\0(\\d+)\0", lambda m: codes[int(m[1])], text)

    def table(self, name, rows):
        # a | inside `code` does not separate cells
        cells = [[c.strip() for c in re.split(r"\|(?=(?:[^`]*`[^`]*`)*[^`]*$)", row.strip().strip("|"))] for row in rows]
        out = ["<table>"]
        if any(cells[0]):
            out.append("<tr>" + "".join(f"<th>{self.inline(name, c)}</th>" for c in cells[0]) + "</tr>")
        for row in cells[2:]:
            out.append("<tr>" + "".join(f"<td>{self.inline(name, c)}</td>" for c in row) + "</tr>")
        return "\n".join(out + ["</table>"])

    def convert(self, name):
        out, lines, i = [], self.texts[name].split("\n"), 0
        while i < len(lines):
            line = lines[i]
            start = i
            if not line.strip():
                i += 1
            elif line.startswith("```"):
                i = lines.index("```", i + 1)
                language = line[3:].split(" ")[0]
                out.append(f'<pre><code class="language-{language or "text"}">' + html.escape("\n".join(lines[start + 1:i]), quote=False) + "</code></pre>")
                i += 1
            elif line.startswith("#"):
                level, title = len(line) - len(line.lstrip("#")), line.lstrip("# ")
                out.append(f'<h{level} id="{self.ids[name, slug(title)]}">{self.inline(name, title)}</h{level}>')
                i += 1
            elif line.startswith("|"):
                while i < len(lines) and lines[i].startswith("|"):
                    i += 1
                out.append(self.table(name, lines[start:i]))
            elif line.startswith("> "):
                while i < len(lines) and lines[i].startswith(">"):
                    i += 1
                out.append('<div class="note">' + self.inline(name, " ".join(l[2:] for l in lines[start:i])) + "</div>")
            elif re.match(r"(-|\d+\.) ", line):
                items = []
                while i < len(lines) and (re.match(r"(-|\d+\.) ", lines[i]) or lines[i].startswith("  ")):
                    if lines[i].startswith("  "):
                        items[-1] += " " + lines[i].strip()
                    else:
                        items.append(lines[i].split(" ", 1)[1])
                    i += 1
                tag = "ul" if line.startswith("-") else "ol"
                out.append(f"<{tag}>\n" + "\n".join(f"<li>{self.inline(name, item)}</li>" for item in items) + f"\n</{tag}>")
            else:
                while i < len(lines) and lines[i].strip() and not re.match(r"```|#|\||> |- ", lines[i]):
                    i += 1
                out.append("<p>" + self.inline(name, " ".join(lines[start:i])) + "</p>")
        return "\n".join(out)

    def navigation(self):
        out = []
        for name, text in self.texts.items():
            for level, title in self.headings(text):
                if level <= 2:
                    kind = ' class="chapter"' if level == 1 else ""
                    out.append(f'<a{kind} href="#{self.ids[name, slug(title)]}">{html.escape(title.replace("`", ""))}</a>')
        return "\n".join(out)


def replace_between(page, marker, content):
    pattern = re.compile(f"(<!-- {marker} -->\n).*?(<!-- /{marker} -->)", re.S)
    assert len(pattern.findall(page)) == 1, f"marker {marker} not found in index.html"
    return pattern.sub(lambda m: m[1] + content + "\n" + m[2], page)


def main():
    site = Site()
    page = PAGE.read_text(encoding="utf-8")
    new = replace_between(page, "nav", site.navigation())
    new = replace_between(new, "content", "\n\n".join(site.convert(name) for name in FILES))
    if "--check" in sys.argv:
        if new != page:
            sys.exit("docs/index.html is out of date: run python3 docs/build_site.py")
    elif new != page:
        PAGE.write_text(new, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
