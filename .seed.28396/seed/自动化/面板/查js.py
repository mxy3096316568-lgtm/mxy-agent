# 查面板页面里的 <script> 块语法（Termux 没装 node，用 python 的 esprima）
# 用法：python3 自动化/面板/查js.py 自动化/面板/static/index.html [应用页.html ...]
# 除了 JS 语法，还查 <script>/<style> 标签是否配对、有没有被截断（缺 </html>）。
import re, esprima, sys

if len(sys.argv) < 2:
    sys.exit("用法：python3 查js.py <页面.html> [更多.html ...]")

坏 = 0
for f in sys.argv[1:]:
    s = open(f, encoding='utf-8').read()
    # 整页（index.html）：标签必须配对，否则 WebView 拿到的是半截文件
    if "<html" in s.lower():
        for 标 in ("script", "style", "body", "html"):
            开 = len(re.findall(r'<%s[\s>]' % 标, s, re.I))
            闭 = len(re.findall(r'</%s>' % 标, s, re.I))
            if 开 != 闭:
                坏 += 1
                print(f, '截断:', '<%s>' % 标, 开, '个开 /', 闭, '个闭')
        if not s.rstrip().lower().endswith("</html>"):
            坏 += 1
            print(f, '截断: 结尾不是 </html>')
    for i, blk in enumerate(re.findall(r'<script[^>]*>(.*?)</script>', s, re.S)):
        try:
            esprima.parseScript(blk)
            print(f, '块', i, 'ok')
        except Exception as e:
            坏 += 1
            print(f, '块', i, '错:', e)
sys.exit(1 if 坏 else 0)
