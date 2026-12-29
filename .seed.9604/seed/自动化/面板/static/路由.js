/* ── 路由.js ──
   hash 是唯一的路由来源，形状：
     #/<应用id>            例 #/系统
     #/<应用id>/<子段>     例 #/系统/设备   #/早报/2026-12-26.md
   子段整段当一个字符串给页面（工具.子），里面再分几层由页面自己 split。

   另外记着「底栏每一格上次停在哪」：切走再切回来会落回原来的里层。
   记的是 hash 原文（#/早报/2026-…），不是层级名字。 */
(function () {
  const 记路 = (function () {
    try { return JSON.parse(sessionStorage.getItem("面板记路") || "{}") || {}; }
    catch (e) { return {}; }
  })();

  function 编(s) { return encodeURIComponent(s); }

  function 解析(hash) {
    const 原 = String(hash || "").replace(/^#\/?/, "");
    const 段 = 原.split("/");
    const id = decodeURIComponent(段[0] || "") || "聊天";
    const 子 = 段.length > 1 ? decodeURIComponent(段.slice(1).join("/")) : "";
    return { id: id, 子: 子 };
  }

  function 拼(id, 子) {
    return "#/" + 编(id) + (子 ? "/" + 编(子) : "");
  }

  function 存记路() {
    try { sessionStorage.setItem("面板记路", JSON.stringify(记路)); } catch (e) {}
  }

  /* 把当前地址记到它所属那一格名下（归格函数由壳给） */
  function 记当前(归格) {
    try {
      const r = 解析(location.hash);
      const 格 = (typeof 归格 === "function") ? 归格(r.id) : r.id;
      if (记路[格] === location.hash) return;
      记路[格] = location.hash;
      存记路();
    } catch (e) {}
  }

  function 跳(h) {
    if (location.hash === h) return;
    location.hash = h;
  }

  window.RT = { 解析: 解析, 拼: 拼, 记路: 记路, 记当前: 记当前, 跳: 跳 };
})();
