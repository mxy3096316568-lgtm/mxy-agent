插件目录约定
----------------
plugins/<任意目录名>/plugin.json

plugin.json 字段：
  name        工具名（模型看到的名字，别和内置工具重名）
  description 给模型看的说明，写清楚什么时候用它
  command     真正执行的 shell 命令，工作目录 = 工作区根
  params      参数 JSON Schema（原样给模型）
  confirm     true = 每次执行前要你点 y 确认；false = 直接跑

参数怎么传进来：
  环境变量 MXY_PLUGIN_ARGS，是模型传的完整 JSON，例如
  {"name":"查天气","city":"深圳"}
  脚本里用 $MXY_PLUGIN_ARGS 取，或 jq -r .city 解。

注意：
  · 加插件只要丢目录 + 重启 mxy，不用改内核，也不受内核锁影响；
  · 插件崩了只影响它自己，本体不动；
  · 返回值按行文本给模型，过长会被截断（MAX_TOOL_OUTPUT）。
