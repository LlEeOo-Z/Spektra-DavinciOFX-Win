# -*- coding: utf-8 -*-
"""把配图后的 primer Markdown 排版成 PDF：markdown-it → HTML → Edge headless print。"""
import io, os, re, subprocess, sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
DOCS = r"D:\project\SpektraLab-main\docs"
MD = os.path.join(DOCS, "COLOR-SCIENCE-PRIMER.zh-CN.md")
HTML = os.path.join(DOCS, "_primer-build.html")
PDF = os.path.join(DOCS, "COLOR-SCIENCE-PRIMER.zh-CN.pdf")

from markdown_it import MarkdownIt
md = MarkdownIt("commonmark", {"html": False, "breaks": False}).enable("table")
body = md.render(open(MD, encoding="utf-8").read())

# 图片 → figure + figcaption（alt 文本就是图注）
body = re.sub(
    r'<img src="([^"]+)" alt="([^"]*)"\s*/?>',
    lambda m: f'<figure><img src="{m.group(1)}"/><figcaption>{m.group(2)}</figcaption></figure>',
    body,
)

CSS = """
@page { size: A4; margin: 18mm 16mm 20mm 16mm; }
* { box-sizing: border-box; }
body { font-family: "Microsoft YaHei", "Noto Sans SC", sans-serif; font-size: 10.5pt;
       line-height: 1.75; color: #1a1a1a; margin: 0; }
h1 { font-size: 17pt; font-weight: 700; margin: 1.4em 0 0.6em; padding-bottom: 0.3em;
     border-bottom: 2px solid #333; page-break-after: avoid; }
body > h1:first-child { font-size: 21pt; border-bottom: 3px double #333; margin-top: 0; }
h2 { font-size: 14pt; font-weight: 700; margin: 1.3em 0 0.5em; page-break-after: avoid; }
h3 { font-size: 11.5pt; font-weight: 700; margin: 1.1em 0 0.4em; page-break-after: avoid; }
p { margin: 0.5em 0; }
ul, ol { margin: 0.4em 0; padding-left: 1.6em; }
li { margin: 0.2em 0; }
blockquote { margin: 0.8em 0; padding: 0.4em 1em; background: #f6f6f6;
             border-left: 3px solid #999; color: #444; }
blockquote p { margin: 0.3em 0; }
code { font-family: Consolas, "Courier New", monospace; font-size: 9pt; background: #f2f2f2;
       padding: 0.1em 0.35em; border-radius: 3px; }
pre { background: #f5f5f5; border: 1px solid #ddd; border-radius: 6px; padding: 0.7em 1em;
      font-size: 8.8pt; line-height: 1.5; overflow-wrap: break-word; white-space: pre-wrap;
      page-break-inside: avoid; }
pre code { background: none; padding: 0; }
table { border-collapse: collapse; width: 100%; margin: 0.8em 0; font-size: 9.3pt;
        page-break-inside: avoid; }
th, td { border: 1px solid #bbb; padding: 0.32em 0.6em; text-align: left;
         vertical-align: top; }
th { background: #efefef; font-weight: 700; }
tr:nth-child(even) td { background: #fafafa; }
hr { border: none; border-top: 1px solid #ccc; margin: 1.2em 0; }
figure { margin: 0.9em auto; text-align: center; page-break-inside: avoid; }
figure img { max-width: 100%; max-height: 165mm; }
figcaption { font-size: 8.8pt; color: #555; margin-top: 0.35em; line-height: 1.5; }
strong { font-weight: 700; }
a { color: #1a4f9c; text-decoration: none; }
"""

html = f"""<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<title>色彩科学入门：从光到胶片，再到 SpektraLab</title>
<style>{CSS}</style></head><body>
{body}
</body></html>"""
open(HTML, "w", encoding="utf-8").write(html)
print("HTML written:", HTML)

edge = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
cmd = [edge, "--headless", "--disable-gpu", "--no-pdf-header-footer",
       "--run-all-compositor-stages-before-draw", "--virtual-time-budget=30000",
       f'--print-to-pdf="{PDF}"', f'file:///{HTML.replace(os.sep, "/")}']
r = subprocess.run(" ".join(cmd), capture_output=True, text=True, timeout=180,
                   encoding="utf-8", errors="replace")
print("edge rc:", r.returncode, r.stderr[:300] if r.stderr else "")
print("PDF exists:", os.path.exists(PDF), os.path.getsize(PDF) if os.path.exists(PDF) else 0)
