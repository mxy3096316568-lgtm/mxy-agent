# 打包前语法检查踩坑

## `检查.sh` 的解析器选择

- `node --check` 最准，但 Termux 的 `nodejs-lts` 包 **下载总被截断**（两次都在 `Get:1 ... nodejs-lts` 处停住，装不上）。所以现在默认走 esprima。
- esprima 对 `ui.iife.js` 报 `Line 1: Invalid regular expression`，是**误报**（原版文件就报，不是我们改出来的）。脚本里对 "Invalid regular expression" 单独降级成警告，不阻塞。
- 判定要看：改了哪个文件、那个文件是不是也在误报名单里。别一看到 ✗ 就以为是自己写坏了。

## 我犯过的错（2026-12-14）

往 `bundle-9.js` 里插入 `window.mxyCash` 时，插入点选在 `window.rkBoost=function(){...}` 之后，
原文那里是 `},window.rkBusKing=function(){`，我插成了 `};\n,window.rkBusKing` → 行首逗号 → 整个 bundle 解析失败，
游戏直接报「打不开 / Unexpected token ','」。

**教训**：往压缩过的 JS 里插函数，插入点前必须自己补分号 `;`，并用表达式续接（`},下一步`），
或者干脆在语句边界插入，别依赖 ASI。

## 插桩的正确做法（bundle-9.js 这种 IIFE 密集的压缩文件）

1. 找一个**已存在的**官方调试出口当锚点，例如 `window.rkBoost=function(){...}`（用花括号配平找到结束位置）。
2. 在它**后面**插入 `;` + 自己的函数定义 + `;`，再继续原文本。
3. 自检：`s.count('{')-s.count('}')` 和 `s.count('(')-s.count(')')` 都应为 0；
   `re.findall(r'\n\s*,', s)` 应为 0（行首逗号是这次翻车的元凶）。
4. 跑 `bash 自动化/taptap/检查.sh <目录>`。
