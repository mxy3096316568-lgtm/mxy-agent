#!/usr/bin/env python3
"""启发式统计 C 源码规模/复杂度/重复度。
用法: python3 复杂度扫描.py <src目录>
局限: 正则切函数、按关键字数分母估算圈复杂度、六行窗口查重复。
不能完整解析 C 语法，结果只是近似值，不得当精准语义分析。
"""
import re, sys, os, collections

KEYWORDS = ('if', 'for', 'while', 'case', '&&', '||', '?', 'catch')

def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    t = re.sub(r'//[^\n]*', '', t)
    return t

def strip_strings(t):
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', t)

def split_functions(t):
    """返回 [(name, start_line, end_line, body)]，近似：顶层 { 到匹配 }。"""
    out = []
    i, n = 0, len(t)
    depth = 0
    fn_start = None
    name = None
    while i < n:
        c = t[i]
        if c == '{':
            if depth == 0:
                # 往上找函数名
                head = t[max(0, i-400):i]
                m = None
                for mm in re.finditer(r'([A-Za-z_\u4e00-\u9fff][\w\u4e00-\u9fff]*)\s*\([^;{}]*\)\s*$', head):
                    m = mm
                if m and m.group(1) not in ('if','for','while','switch','else'):
                    name = m.group(1)
                    fn_start = t.count('\n', 0, i) + 1
                else:
                    name = '<block>'
                    fn_start = t.count('\n', 0, i) + 1
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0 and name is not None:
                end = t.count('\n', 0, i) + 1
                out.append((name, fn_start, end, t[t.rfind('{', 0, i)+1:i]))
                name = None
        i += 1
    return out

def complexity(body):
    b = strip_strings(body)
    n = 1
    n += len(re.findall(r'\bif\s*\(', b))
    n += len(re.findall(r'\bfor\s*\(', b))
    n += len(re.findall(r'\bwhile\s*\(', b))
    n += len(re.findall(r'\bcase\s+', b))
    n += len(re.findall(r'\belse\s+if', b))
    n += b.count('&&') + b.count('||') + b.count('?')
    return n

def max_nest(body):
    d = m = 0
    for ch in strip_strings(body):
        if ch == '{':
            d += 1
            m = max(m, d)
        elif ch == '}':
            d -= 1
    return m

def main():
    d = sys.argv[1]
    files = sorted(f for f in os.listdir(d) if f.endswith(('.c', '.h')))
    third = {'cJSON.c', 'cJSON.h'}
    own_c = [f for f in files if f.endswith('.c') and f not in third]
    total = collections.Counter()
    funcs = []
    lines_c = lines_h = 0
    for f in own_c:
        t = open(os.path.join(d, f), errors='replace').read()
        lines_c += t.count('\n')
        body = strip_comments(t)
        total['TODO'] += len(re.findall(r'\bTODO\b', t))
        total['FIXME'] += len(re.findall(r'\bFIXME\b', t))
        total['assert'] += len(re.findall(r'\bassert\s*\(', body))
        total['goto'] += len(re.findall(r'\bgoto\b', body))
        total['strcat'] += len(re.findall(r'\bstrcat\s*\(', body))
        for (nm, s, e, bd) in split_functions(body):
            funcs.append((f, nm, e - s + 1, complexity(bd), max_nest(bd)))
    for f in [x for x in files if x.endswith('.h') and x not in third]:
        lines_h += open(os.path.join(d, f), errors='replace').read().count('\n')

    n = len(funcs)
    avg_len = sum(f[2] for f in funcs) / n if n else 0
    avg_cc = sum(f[3] for f in funcs) / n if n else 0
    dist = collections.Counter()
    for f in funcs:
        cc = f[3]
        k = '1-5' if cc <= 5 else '6-10' if cc <= 10 else '11-20' if cc <= 20 else '21-30' if cc <= 30 else '>30'
        dist[k] += 1
    print(f'.c 行数 {lines_c}  .h 行数 {lines_h}  自有函数 {n}')
    print(f'平均函数行数 {avg_len:.1f}  平均圈复杂度 {avg_cc:.1f}')
    print('复杂度分布:', dict(dist))
    print('>=30 的函数:')
    for f in sorted(funcs, key=lambda x: -x[3])[:10]:
        if f[3] >= 21:
            print(f'   {f[0]:<14}{f[1]:<28} 行{f[2]:<5} 复杂{f[3]:<4} 嵌套{f[4]}')
    print('最长函数:')
    for f in sorted(funcs, key=lambda x: -x[2])[:8]:
        print(f'   {f[0]:<14}{f[1]:<28} {f[2]} 行')
    print('最大嵌套深度:', max((f[4] for f in funcs), default=0))
    print('计数:', dict(total))

    # 六行窗口重复
    win = collections.Counter()
    for f in own_c:
        ls = [l.strip() for l in strip_comments(open(os.path.join(d, f), errors='replace').read()).split('\n')]
        ls = [l for l in ls if l]
        for i in range(len(ls) - 5):
            w = '\n'.join(ls[i:i+6])
            win[w] += 1
    dup = sum(v - 1 for v in win.values() if v > 1)
    tot_w = sum(win.values())
    print(f'六行窗口重复 {dup}/{tot_w} = {dup/tot_w*100:.2f}%' if tot_w else '无')

if __name__ == '__main__':
    main()
