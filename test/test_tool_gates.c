/* 工具闸门回归（9.1.14 批 5 加的）：每个工具名 × 每道闸门打印一行，
 * 输出必须与 test/test_tool_gates.golden 一字不差。golden 是换成工具特性表
 * **之前**跑出来的快照，闸门松一格、紧一格都会在这里露出来。
 *
 * run_tests.sh 会带着跑（test_tool_gates.c + src 下除 core.c / main.c 的源码）。
 */
#include "../src/core.c"
#include <stdio.h>

static const char *名字[] = {"读文件", "写文件", "改文件", "列目录", "搜内容", "执行命令",
                             "跑Python", "取网页", "手机", "管理技能", "管理工具包", "取工具",
                             "调用工具", "自动化", "上下文管理", "看图", "不存在的工具"};

static const char *参数(const char *n) {
    if (!strcmp(n, "执行命令")) return "{\"command\":\"ls\"}";
    if (!strcmp(n, "跑Python")) return "{\"code\":\"print(1)\"}";
    if (!strcmp(n, "手机")) return "{\"action\":\"notify\"}";
    if (!strcmp(n, "管理技能")) return "{\"action\":\"list\"}";
    if (!strcmp(n, "管理工具包")) return "{\"action\":\"list\"}";
    if (!strcmp(n, "上下文管理")) return "{\"action\":\"status\"}";
    return "{\"path\":\"03-临时/a.txt\",\"content\":\"x\"}";
}

int main(void) {
    Config cfg;
    config_init(&cfg);
    Session *s = session_new(&cfg, (SessionCallbacks){0});
    if (!s) { printf("session_new failed\n"); return 1; }

    /* 五种配置组合，逐个工具打印三道闸的结果 */
    for (int 配置 = 0; 配置 < 6; 配置++) {
        cfg.auto_allow = !(配置 == 1 || 配置 == 2 || 配置 == 3);
        cfg.shell_confirm = (配置 == 2 || 配置 == 3);
        cfg.tool_confirm = (配置 == 3 || 配置 == 4);
        cfg.kernel_lock = !(配置 == 5);
        for (int 只读 = 0; 只读 <= 1; 只读++) {
            core_set_readonly(只读);
            for (int i = 0; i < (int)(sizeof(名字) / sizeof(名字[0])); i++) {
                const char *n = 名字[i];
                cJSON *a = cJSON_Parse(参数(n));
                int 只读白名单 = 只读工具(n);
                int 要确认 = tool_needs_confirm(s, n, a);
                const char *确认类型 = tool_confirm_kind(s, n, a);
                char *拒 = 防注入闸(s, n, a);
                printf("配置%d 只读%d %-12s 白名单=%d 要确认=%d 类型=%s 硬拒=%s\n",
                       配置, 只读, n, 只读白名单, 要确认, 确认类型, 拒 ? 拒 : "-");
                free(拒);
                cJSON_Delete(a);
            }
        }
    }
    session_free(s);
    return 0;
}
