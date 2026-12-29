/* ── 生命周期.js ──
   每个应用（含「更多」）一块常驻屏：第一次进时挂载一次，之后切底栏只切显示/隐藏，
   不再重建 DOM —— 里层状态（系统页的用量/设备页签、早报的详情、聊天滚动位置）都留着。

   页面照旧写：
     window.挂载 = function (根, 工具) { … }     // 只有第一次进这个应用时跑一次
     window.子路由 = function (子, 根, 工具) { … } // hash 里子段变了时跑（可选）
     window.激活 = function () {} / window.失活 = function () {}  // 切进/切走（可选）

   计时器和 SSE 由这里托管：工具.每 / 工具.实时 注册一次就够，
   切走自动停（不耗电），切回自动续，页面不用自己管。 */
(function () {
  const 屏表 = Object.create(null);
  let 当前屏 = null;

  function 编(s) { return encodeURIComponent(s); }
  function 记错(屏, e) {
    console.error(e);
    if (window.壳报) window.壳报("页面出错：" + ((e && e.message) || e), true);
  }

  /* ---------- 接口调用 ---------- */
  async function 调接口(id, sub, params) {
    let url = "/api/" + 编(id);
    if (sub) url += "/" + 编(sub);
    if (params) url += "?" + new URLSearchParams(params).toString();
    const r = await fetch(url, {cache: "no-store"});
    const d = await r.json();
    if (d && d.错误) throw new Error(d.错误);
    return d;
  }

  /* ---------- 计时器 ---------- */
  function 开每(屏, 条) {
    if (条.t) return;
    条.t = setInterval(function () {
      if (document.hidden) return;
      try { 条.fn(); } catch (e) { 记错(屏, e); }
    }, 条.ms);
  }
  function 关每(条) {
    if (条.t) { clearInterval(条.t); 条.t = null; }
  }

  /* ---------- 实时推送（SSE） ----------
     服务端算，只有结果变了才发。切走真断连接，不然屏幕关了它还在刷。 */
  function 建推(屏, 条) {
    let src = null, 关 = false, 停 = false;
    /* 「更多」那块屏没有应用 id，走 /sse/（主页卡片清单） */
    const aid = (屏.id === "更多") ? "" : 屏.id;

    function 连() {
      if (关 || 停) return;
      const url = "/sse/" + 编(aid)
                + (条.sub ? "/" + 编(条.sub) : "")
                + "?间隔=" + (条.间隔 || 3);
      src = new EventSource(url);
      src.onmessage = function (ev) {
        try { 条.fn(JSON.parse(ev.data)); }
        catch (e) {
          console.error("[实时 " + 条.sub + "]", e);
          if (window.壳报) window.壳报("实时推送出错：" + ((e && e.message) || e), true);
        }
      };
      src.onerror = function () {
        if (src && src.readyState === 2 && !关 && !停) setTimeout(连, 3000);
      };
    }

    条.柄 = {
      续: function () { 停 = false; if (!src) 连(); },
      停: function () { 停 = true; if (src) { src.close(); src = null; } },
      断: function () { 关 = true; if (src) { src.close(); src = null; } },
    };
    连();
  }

  /* ---------- 页面拿到的那只「工具」 ---------- */
  function 建工具(屏) {
    const id = 屏.id;
    return {
      应用: id,
      get 子() { return 屏.子; },
      去子: function (段) {
        window.RT.跳(window.RT.拼(id, 段 || ""));
      },
      /* 悄悄改地址（不触发 hashchange、不重挂页面），页面自己已经画好里层时用 */
      改地址: function (段) {
        const 想 = window.RT.拼(id, 段 || "");
        try {
          if (location.hash === 想) return;
          history.replaceState(null, "", location.pathname + 想);
          window.RT.记当前(window.归格);
        } catch (e) {}
      },
      当返回: function (fn) { 屏.返回 = (typeof fn === "function") ? fn : null; },
      每: function (ms, fn) {
        const 条 = { ms: ms, fn: fn, t: null };
        屏.每表.push(条);
        if (屏.活) 开每(屏, 条);
        return 条;
      },
      每次可见: function (fn) {
        if (typeof fn === "function") 屏.可见表.push(fn);
      },
      实时: function (sub, fn, 间隔) {
        const 条 = { sub: sub || "", fn: fn, 间隔: 间隔 || 3, 柄: null };
        屏.推表.push(条);
        if (屏.活) 建推(屏, 条);
        return 条;
      },
      api: function (sub, params) { return 调接口(id, sub, params); },
      $id: function (i) { return 屏.根 ? 屏.根.querySelector('[id="' + i + '"]') : null; },
      esc: esc,
    };
  }

  /* ---------- 建屏 / 激活 / 失活 ---------- */
  function 建(id, 根, 跑脚本, 自带挂载, 初子) {
    if (屏表[id]) return 屏表[id];
    const 屏 = {
      id: id, 根: 根 || null, 活: false,
      子: String(初子 == null ? "" : 初子),
      每表: [], 可见表: [], 推表: [],
      返回: null, 挂载: null, 子路由: null, 激活钩: null, 失活钩: null, 报: null,
    };
    屏.工具 = 建工具(屏);
    屏表[id] = 屏;
    if (根) 根.hidden = true;

    const 旧APP = window.APP, 旧报 = window.报;
    window.APP = (id === "更多") ? null : id;
    window.报 = window.壳报;
    window.挂载 = window.子路由 = window.激活 = window.失活 = null;

    try { if (跑脚本 && 根) 跑脚本(根); } catch (e) { 记错(屏, e); }

    const 挂 = (typeof window.挂载 === "function") ? window.挂载 : 自带挂载;
    if (typeof 挂 === "function" && 根) {
      try { 挂(根, 屏.工具); } catch (e) { 记错(屏, e); }
    }

    屏.挂载 = (typeof 挂 === "function") ? 挂 : null;
    屏.子路由 = (typeof window.子路由 === "function") ? window.子路由 : null;
    屏.激活钩 = (typeof window.激活 === "function") ? window.激活 : null;
    屏.失活钩 = (typeof window.失活 === "function") ? window.失活 : null;
    if (window.报 && window.报 !== window.壳报) 屏.报 = window.报;

    window.挂载 = window.子路由 = window.激活 = window.失活 = null;
    window.APP = 旧APP;
    window.报 = 旧报;
    return 屏;
  }

  function 激活(屏) {
    if (屏.活) return;
    屏.活 = true;
    屏.每表.forEach(function (条) { 开每(屏, 条); });
    屏.推表.forEach(function (条) { if (!条.柄) 建推(屏, 条); else 条.柄.续(); });
    屏.可见表.forEach(function (f) { try { f(); } catch (e) { 记错(屏, e); } });
    if (屏.激活钩) { try { 屏.激活钩(); } catch (e) { 记错(屏, e); } }
  }

  function 失活(屏) {
    if (!屏 || !屏.活) return;
    屏.活 = false;
    屏.每表.forEach(关每);
    屏.推表.forEach(function (条) { if (条.柄) 条.柄.停(); });
    if (屏.失活钩) { try { 屏.失活钩(); } catch (e) { 记错(屏, e); } }
  }

  /* hash 里的子段变了：更新 屏.子（工具.子 是 getter，跟着变）再叫页面的 子路由 */
  function 设子(id, 子) {
    const 屏 = 屏表[id];
    if (!屏) return null;
    const 新 = String(子 == null ? "" : 子);
    const 变 = (屏.子 !== 新);
    屏.子 = 新;
    if (变 && 屏.子路由) {
      try { 屏.子路由(新, 屏.根, 屏.工具); } catch (e) { 记错(屏, e); }
    }
    return 屏;
  }

  /* 切到某个屏：别的停、这个亮 */
  function 切到(id) {
    const 屏 = 屏表[id];
    if (!屏) return null;
    if (当前屏 && 当前屏 !== 屏) 失活(当前屏);
    当前屏 = 屏;
    window.APP = (id === "更多") ? null : id;
    window.报 = 屏.报 || window.壳报;
    Object.keys(屏表).forEach(function (k) {
      const s = 屏表[k];
      if (s.根) s.根.hidden = (s !== 屏);
    });
    激活(屏);
    return 屏;
  }

  /* 标签页切到后台：所有连接都停，别让屏幕关了还在刷 */
  document.addEventListener("visibilitychange", function () {
    if (document.hidden) {
      Object.keys(屏表).forEach(function (k) {
        屏表[k].推表.forEach(function (条) { if (条.柄) 条.柄.停(); });
      });
      return;
    }
    if (!当前屏 || !当前屏.活) return;
    当前屏.可见表.forEach(function (f) { try { f(); } catch (e) {} });
    当前屏.推表.forEach(function (条) { if (条.柄) 条.柄.续(); });
  });

  /* 老接口（全局版）留着兜底，都转给当前屏 */
  window.每 = function (ms, fn) { return 当前屏 ? 当前屏.工具.每(ms, fn) : null; };
  window.每次可见 = function (fn) { if (当前屏) 当前屏.工具.每次可见(fn); };
  window.实时 = function (sub, fn, 间隔) { return 当前屏 ? 当前屏.工具.实时(sub, fn, 间隔) : null; };
  window.api = function (sub, params) { return 调接口(当前屏 ? 当前屏.id : "", sub, params); };

  window.屏管 = {
    取: function (id) { return 屏表[id] || null; },
    建: 建,
    设子: 设子,
    切到: 切到,
    当前: function () { return 当前屏; },
    列表: function () { return 屏表; },
  };
})();
