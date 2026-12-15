/*
 * skills.h —— Skill 读取
 *
 * 对应项目表 7.1。
 * skills 目录下 .md 的内容拼进系统提示词，合计最多 12000 字。
 */
#ifndef MXY_SKILLS_H
#define MXY_SKILLS_H

#include "config.h"

/* 读所有 Skill 拼成一段文本（新分配）。没有则返回空串 */
char *skills_read_all(const Config *cfg);

/* 列出 Skill，给人看（新分配） */
char *skills_list_text(const Config *cfg);

/* 只读索引：每个 Skill 的名字 + 一句话（从 <!-- 描述: xxx --> 取），不读全文 */
char *skills_read_index(const Config *cfg);

#endif
