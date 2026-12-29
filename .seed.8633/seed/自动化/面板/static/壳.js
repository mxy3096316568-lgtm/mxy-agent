/* ── 壳.js ──
   外壳：底栏 / 主题 / 主页卡片墙 / 主题 / 返回键。
   路由 → 路由.js（window.RT）；页面生命周期（挂载·激活·计时器·SSE）→ 生命周期.js（window.屏管）。
   这一层只管「壳自己那点事」，不再碰页面的计时器和推送。 */

const $  = s => document.querySelector(s);
const esc = s => String(s == null ? "" : s).replace(/[&<>"']/g,
  c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));

/* 页顶报错条：页面自己没定义 window.报 时用它兜底。 */
let 壳提示条 = null, 壳提示定时 = null;
window.壳报 = function (s, 坏) {
  console.error(s);
  if (!document.body) return;
  if (!壳提示条) {
    壳提示条 = document.createElement("div");
    壳提示条.style.cssText = "position:fixed;left:10px;right:10px;"
      + "top:calc(var(--sat,0px) + 8px);z-index:9999;padding:7px 11px;"
      + "border-radius:12px;font-size:12px;line-height:1.4;pointer-events:none;"
      + "background:rgba(255,107,107,.16);border:1px solid rgba(255,107,107,.45);"
      + "color:#ffb4b4;transition:opacity .3s";
    document.body.appendChild(壳提示条);
  }
  壳提示条.textContent = String(s || "");
  壳提示条.style.opacity = "1";
  clearTimeout(壳提示定时);
  壳提示定时 = setTimeout(() => { 壳提示条.style.opacity = "0"; }, 6000);
};
window.报 = window.壳报;

let APPS = [];
let 上次清单签 = "";

/* ---------- 9.1.17（D-03）：POST 自动带 CSRF token ----------
   服务端要求 X-MXY-Token 头；token 在 index.html 的 meta 里（服务端渲染时填进去）。
   这里兜一层 window.fetch，页面里所有 fetch 都自动带上，页面作者不用管。 */
const MXY_TOKEN = (document.querySelector('meta[name="mxy-token"]') || {}).content || "";
（function () {
  const 原fetch = window.fetch;
  window.fetch = function (url, opts) {
    const o = Object.assign({}, opts || {});
    const m = (o.method || "GET").toUpperCase();
    if (m !== "GET" && m !== "HEAD" && MXY_TOKEN) {
      const h = new Headers(o.headers || {});
      if (!h.has("X-MXY-Token")) h.set("X-MXY-Token", MXY_TOKEN);
      o.headers = h;
    }
    return 原fetch(url, o);
  };
})();

/* ---------- 应用清单 ---------- */
async function 拉清单() {
  try {
    const d = await (await fetch("/api/_apps", {cache: "no-store"})).json();
    APPS = d.应用 || [];
  } catch (e) { APPS = []; }
  return APPS;
}

/* ---------- 底栏四格 ----------
   名单看 #tabbar 的 data-tab；哪个应用归哪一格看 meta.py 的 从属（后端随 /api/_apps 给）。 */
function 底栏格() {
  return Array.from(document.querySelectorAll("#tabbar .tab"))
    .map(b => b.dataset.tab).filter(t => t !== "更多");
}
function 是常用(id) { return 底栏格().indexOf(id) >= 0; }
function 归格(id) {
  if (是常用(id)) return id;
  const a = APPS.find(x => x.id === id);
  return (a && a.从属) || "更多";
}
function 进更多(a) { return !是常用(a.id) && !a.从属; }
function 设选中(tab) {
  document.querySelectorAll("#tabbar .tab").forEach(b => {
    b.setAttribute("aria-selected", b.dataset.tab === tab ? "true" : "false");
  });
}

/* ---------- 卡片墙（「更多」屏） ---------- */
const 色相 = [196, 268, 152, 320, 38, 214, 288, 172];
function 画主页() {
  const g = $("#grid");
  if (!g) return;
  if (!APPS.length) {
    g.innerHTML = '<div class="empty">还没有应用<br><small>在 应用/ 下建个目录就有</small></div>';
    return;
  }
  const 显 = APPS.filter(进更多);
  if (!显.length) {
    g.innerHTML = '<div class="empty">都在这儿了<br><small>别的应用都在底栏</small></div>';
    return;
  }
  g.innerHTML = 显.map((a, i) => `
    <button class="app" data-id="${esc(a.id)}"
            style="--hue:${色相[i % 色相.length]};animation-delay:${Math.min(i * 55, 440)}ms">
      <span class="ico">${a.icon}</span>
      <span class="nm">${esc(a.name)}</span>
      <span class="ds">${esc(a.desc)}</span>
      ${a.摘要 ? `<span class="sum">${esc(a.摘要)}</span>` : ""}
      ${a.错误 ? '<span class="bad">加载失败</span>' : ""}
    </button>`).join("");
  g.querySelectorAll(".app").forEach(el => {
    el.onclick = () => { location.hash = "#/" + encodeURIComponent(el.dataset.id); };
  });
}

/* 显示/隐藏切换时，动画只播一次；重播要先把 animation 清掉再塞回去 */
function 重播(el, 名, 时长) {
  if (!el) return;
  el.style.animation = "none";
  void el.offsetWidth;
  el.style.animation = 名 + " " + 时长 + " var(--ease)";
}

/* 插进 section 的 <script> 不会自己跑，得重插一遍 */
function 跑脚本(root) {
  root.querySelectorAll("script").forEach(old => {
    const s = document.createElement("script");
    for (const at of old.attributes) s.setAttribute(at.name, at.value);
    s.textContent = old.textContent;
    old.parentNode.replaceChild(s, old);
  });
}

/* ---------- 开屏 ----------
   每个应用一块常驻 section（id="屏-<应用id>"），第一次进才拉 HTML 建屏；
   以后再来只是 hidden 切换，页面里的状态全在。 */
const 屏容器 = {};
function 取容器(id) {
  if (屏容器[id]) return 屏容器[id];
  let 根 = document.getElementById("屏-" + id);
  /* 聊天屏在 index.html 里就写好了，id 叫 view：页.html 里 滚 = document.getElementById("view") */
  if (!根 && id === "聊天") 根 = document.getElementById("view");
  if (!根) {
    根 = document.createElement("section");
    根.className = "屏";
    根.id = "屏-" + id;
    根.hidden = true;
    const 底 = $("#tabbar");
    if (底 && 底.parentNode) 底.parentNode.insertBefore(根, 底);
    else document.body.appendChild(根);
  }
  屏容器[id] = 根;
  return 根;
}

async function 开屏(id, 子, 名, 图标) {
  if (屏管.取(id)) return 屏管.取(id);
  if (id === "更多") {
    画主页();
    const 屏 = 屏管.建("更多", 取容器("更多"), null, function (根, 工具) {
      拉清单().then(画主页);
      工具.实时("", function (d) {
        if (!d || !d.应用) return;
        const 签 = JSON.stringify(d.应用);
        if (签 === 上次清单签) return;
        上次清单签 = 签;
        APPS = d.应用;
        画主页();
      }, 2);
    }, 子);
    return 屏;
  }
  const 根 = 取容器(id);
  let html = "";
  try {
    const r = await fetch("/app/" + encodeURIComponent(id), {cache: "no-store"});
    html = r.ok ? await r.text() : `<div class="empty">页面没找到：${esc(id)}</div>`;
  } catch (e) {
    html = `<div class="empty">加载失败：${esc((e && e.message) || e)}</div>`;
  }
  根.innerHTML = html;
  const 屏 = 屏管.建(id, 根, 跑脚本, null, 子);
  return 屏;
}

/* ---------- 标题 / 选中的格 ---------- */
function 画头(id) {
  const a = APPS.find(x => x.id === id);
  const 名 = a ? a.name : id;
  const t = $("#ttl"); if (t) t.textContent = (a ? a.icon + " " : "") + 名;
  const ts = $("#ts"); if (ts) ts.textContent = "";
  const v = $("#vtitle"); if (v) v.textContent = 名;
  const b = $("#back"); if (b) b.style.display = 是常用(id) ? "none" : "";
  /* 「更多」是卡片墙，旧结构里它在 #home、navbar 天然不在场 —— 这里手动收起 */
  const nb = document.querySelector(".navbar");
  if (nb) nb.style.display = (id === "更多" || 是常用(id)) ? "none" : "";
  const 格 = 归格(id);
  设选中(格);
}

/* ---------- 路由 ---------- */
let 建屏中 = false;
async function 路由() {
  const r = RT.解析(location.hash);
  const id = r.id || "聊天";
  const 子 = r.子 || "";
  RT.记当前(归格);
  if (id === "更多") 设选中("更多");
  if (建屏中) return;
  建屏中 = true;
  try {
    const 屏 = await 开屏(id, 子);
    if (!屏) return;
    RT.记当前(归格);
    画头(id);
    屏管.切到(id);
    if (子 !== 屏.子) 屏管.设子(id, 子);
    else if (屏.子路由 && 子) { try { 屏.子路由(子, 屏.根, 屏.工具); } catch (e) {} }
  } finally { 建屏中 = false; }
}

window.addEventListener("hashchange", 路由);

/* 返回键交给 App 调：页面有二级层先退它，不是聊天页退到所属格，聊天页返回 false 让 App 退出
   （Java 侧 MainActivity.java:276 evaluateJavascript 调的，名字别改） */
window.返回上一层 = function () {
  const 屏 = 屏管.当前();
  if (屏 && typeof 屏.返回 === "function") {
    try { 屏.返回(); return true; } catch (e) {}
  }
  const r = RT.解析(location.hash);
  if (r.子) {
    location.hash = RT.拼(r.id, "");
    return true;
  }
  if (r.id === "聊天") return false;
  location.hash = "#/聊天";
  return true;
};

/* ---------- 主题 ---------- */
function 套主题(t) {
  if (t === "亮") document.body.dataset.theme = "亮";
  else delete document.body.dataset.theme;
  try { localStorage.setItem("面板主题", t); } catch (e) {}
  const b = document.getElementById("主题");
  if (b) b.textContent = t === "亮" ? "☀" : "◐";
}
$("#终端").onclick = () => {
  fetch("/api/_termux", {cache: "no-store"}).catch(() => {});
};
$("#主题").onclick = () => {
  套主题(document.body.dataset.theme === "亮" ? "暗" : "亮");
};
$("#back").onclick = () => {
  const 格 = 归格(RT.解析(location.hash).id);
  location.hash = RT.拼(格, "");
};
document.querySelectorAll("#tabbar .tab").forEach(b => {
  b.onclick = () => {
    const t = b.dataset.tab;
    RT.记当前(归格);
    const 根 = RT.拼(t, "");
    let 想 = RT.记路[t] || 根;
    if (location.hash === 想) 想 = 根;
    if (location.hash === 想) return;
    location.hash = 想;
  };
});

/* ---------- 启动：打开就落聊天 ---------- */
(async function boot() {
  let t = "暗";
  try { t = localStorage.getItem("面板主题") || "暗"; } catch (e) {}
  套主题(t);
  if (!location.hash || location.hash === "#" || location.hash === "#/") {
    try { history.replaceState(null, "", location.pathname + "#/聊天"); } catch (e) {}
  }
  /* 先画屏再拉清单：清单回来再补标题（应用名） */
  await 路由();
  拉清单().then(() => { 画主页(); const r = RT.解析(location.hash); 画头(r.id); });
})();
