/*
 * memory.h —— 会话与交接文档
 *
 * 会话存成 JSON，一个会话一个文件，放在 工作区/.会话/ 里。
 * 交接文档在 工作区/05-交接/AGENTS.md。
 */
#ifndef MXY_MEMORY_H
#define MXY_MEMORY_H

#include "cJSON.h"
#include "config.h"

/* 时间戳加 128 位随机数，熵源或缓冲区失败返回 -1。 */
int memory_new_session_id(char *out, size_t n);

/* 存会话。messages 是 cJSON 数组。返回 0 成功 */
int memory_save_session(const Config *cfg, const char *sid,
                        cJSON *messages, const char *title);

#include <sys/stat.h>

/* version 取自实际读取或写入的同一文件。全零表示新会话。 */
int memory_save_version(const Config *cfg, const char *sid, cJSON *messages,
                        const char *title, struct stat *version, int *conflict,
                        unsigned long long *last_hash, int fold_to, const char *fold_card,
                        int fold_in_at);
cJSON *memory_load_version(const Config *cfg, const char *sid, struct stat *version);
int memory_valid_messages(const cJSON *messages);
/* 返回持锁的 fd，用 memory_unlock_target() 释放。 */
int memory_lock_target(const char *path);
void memory_unlock_target(int fd);
/* 加锁读会话（自检用），读完自动释放。 */
cJSON *memory_load_locked(const Config *cfg, const char *sid, struct stat *version);
/* 清掉没人持有的 .lock 残留，返回删除个数；活锁数写进 *活锁。 */
int memory_prune_locks(const Config *cfg, int *活锁);
int memory_atomic_write(const char *path, const char *data, size_t len);

/* 启动时清洗旧备份的非法 UTF-8，保留原始文件。 */
void memory_repair_legacy_backups(const Config *cfg);
/* 找出另一个仍在运行的 MXY 进程号；没有返回 0。 */
long memory_other_instance(const Config *cfg);

/* 读会话，返回完整 JSON 对象（调用方 cJSON_Delete），失败 NULL */
cJSON *memory_load_session(const Config *cfg, const char *sid);

/* 列出会话，返回数组（新的在前），每项 {sid,title,time,count} */
cJSON *memory_list_sessions(const Config *cfg);

/* 删掉一个会话文件（含 .lock / .bak-折）。返回 0 成功 */
int memory_delete_session(const Config *cfg, const char *sid);

/* 取第一条用户消息当标题（新分配） */
char *memory_guess_title(cJSON *messages);

/* ---------- 交接文档 ---------- */

void  memory_init_handoff(const Config *cfg);
char *memory_read_handoff(const Config *cfg);     /* 新分配，超长会截断 */
char *memory_read_full_handoff(const Config *cfg);
int memory_replace_handoff(const Config *cfg, const char *expected, const char *content);
int   memory_write_handoff(const Config *cfg, const char *content);

/* 工作区目录快照（给模型看现状），新分配 */
char *memory_workspace_snapshot(const Config *cfg, int max_lines);

#endif
