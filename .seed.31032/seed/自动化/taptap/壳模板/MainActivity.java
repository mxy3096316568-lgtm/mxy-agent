package com.mxy.shell;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.webkit.JavascriptInterface;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.FrameLayout;

import java.io.BufferedReader;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.util.HashMap;
import java.util.Map;

/**
 * 网页游戏离线壳模板
 *
 * 三件事：
 *  1) 资源从 assets/www 走假域名 https://appassets.mxy.local/ 返回（ES module 在 file:// 下会被 CORS 拦）
 *  2) 真·全屏沉浸：setDecorFitsSystemWindows(false) + 隐藏状态栏导航栏 + 刘海区铺满
 *  3) 可选作弊按钮：assets/www/.cheat.js 存在就显示一个悬浮按钮，每点一次跑一遍那个脚本
 *     .cheat.js 第一行可以写 //@label 按钮文字
 */
public class MainActivity extends Activity {

    private static final String HOST = "https://appassets.mxy.local/";
    private static final String ASSET_ROOT = "www/";
    private WebView web;
    private String cheatJs = null;

    /** 原生桥给网页用的名字 */
    private static final String BRIDGE = "__mxyShell";

    /**
     * 注入到 index.html 的桥脚本。
     * TapTap 小游戏用 window.tap.setDeviceOrientation 请求系统转屏；
     * 没有这个接口时游戏会退化成「自己把画面 CSS 转 90°」，
     * 于是画面竖了、系统还是横的（状态栏位置对不上）。
     */
    private static final String BRIDGE_JS =
            "(function(){"
            + "if(!window." + BRIDGE + "||window.tap)return;"
            + "var S=window." + BRIDGE + ";"
            + "function j(v){try{return JSON.parse(S[v]())}catch(e){return null}}"
            + "window.tap={"
            + "setDeviceOrientation:function(o){try{S.setDeviceOrientation(String((o&&o.value)||'landscape'))}catch(e){}},"
            + "getDeviceInfo:function(){return j('getDeviceInfo')},"
            + "getSystemInfoSync:function(){return j('getSystemInfoSync')}"
            + "};"
            + "var last=null,"
            + "t=setInterval(function(){"
            + "var c=window.RK&&window.RK.channels&&window.RK.channels.orientation;"
            + "if(!c||typeof c.setPreferred!=='function')return;"
            + "clearInterval(t);"
            + "var o=c.setPreferred;"
            + "c.setPreferred=function(v){"
            + "var r=o.apply(this,arguments);"
            + "if(typeof v==='boolean'&&v!==last){last=v;"
            + "try{S.setDeviceOrientation(v?'landscape':'portrait')}catch(e){}}"
            + "return r};"
            + "},120);"
            + "setTimeout(function(){clearInterval(t)},20000);"
            + "})();";

    private static final Map<String, String> MIME = new HashMap<>();

    static {
        MIME.put("html", "text/html");
        MIME.put("js", "text/javascript");
        MIME.put("mjs", "text/javascript");
        MIME.put("css", "text/css");
        MIME.put("json", "application/json");
        MIME.put("wasm", "application/wasm");
        MIME.put("webp", "image/webp");
        MIME.put("png", "image/png");
        MIME.put("jpg", "image/jpeg");
        MIME.put("jpeg", "image/jpeg");
        MIME.put("gif", "image/gif");
        MIME.put("svg", "image/svg+xml");
        MIME.put("ico", "image/x-icon");
        MIME.put("mp3", "audio/mpeg");
        MIME.put("ogg", "audio/ogg");
        MIME.put("wav", "audio/wav");
        MIME.put("m4a", "audio/mp4");
        MIME.put("woff", "font/woff");
        MIME.put("woff2", "font/woff2");
        MIME.put("ttf", "font/ttf");
        MIME.put("otf", "font/otf");
        MIME.put("ktx2", "image/ktx2");
        MIME.put("basis", "application/octet-stream");
        MIME.put("bin", "application/octet-stream");
        MIME.put("glb", "model/gltf-binary");
        MIME.put("gltf", "model/gltf+json");
    }

    @SuppressLint({"SetJavaScriptEnabled"})
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // 注意：此时 decorView 还没建，getInsetsController() 会 NPE。
        // 只做「不需要 decorView」的窗口属性，真正隐藏系统栏放到 setContentView 之后。
        setupWindow();

        web = new WebView(this);
        web.setBackgroundColor(Color.BLACK);

        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        // 让网页能通过 window.__mxyShell 调原生转屏 / 拿设备信息
        web.addJavascriptInterface(new ShellBridge(), BRIDGE);
        s.setDomStorageEnabled(true);
        s.setDatabaseEnabled(true);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setCacheMode(WebSettings.LOAD_NO_CACHE);
        s.setMediaPlaybackRequiresUserGesture(false);
        s.setLoadWithOverviewMode(true);
        s.setUseWideViewPort(true);
        s.setSupportZoom(false);
        s.setBuiltInZoomControls(false);
        if (Build.VERSION.SDK_INT >= 21) {
            s.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        }
        if (Build.VERSION.SDK_INT >= 26) {
            s.setSafeBrowsingEnabled(false);
        }

        web.setWebChromeClient(new WebChromeClient() {
            @Override
            public void onShowCustomView(View v, CustomViewCallback cb) {
            }
        });

        web.setWebViewClient(new WebViewClient() {
            @Override
            public WebResourceResponse shouldInterceptRequest(WebView v, WebResourceRequest req) {
                String u = req.getUrl().toString();
                WebResourceResponse r = serve(u);
                if (r != null) return r;
                if (u.startsWith(HOST)) {
                    return new WebResourceResponse("text/plain", "utf-8", 404, "Not Found",
                            new HashMap<String, String>(), null);
                }
                return null;
            }

            @Override
            public WebResourceResponse shouldInterceptRequest(WebView v, String u) {
                WebResourceResponse r = serve(u);
                if (r != null) return r;
                return super.shouldInterceptRequest(v, u);
            }

            @Override
            public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest req) {
                // 外链一律不开浏览器，保持离线
                return !req.getUrl().toString().startsWith(HOST);
            }
        });

        // 根布局：WebView 铺满 + 可选悬浮按钮
        FrameLayout root = new FrameLayout(this);
        root.addView(web, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        cheatJs = loadCheat();
        if (cheatJs != null) {
            root.addView(buildCheatButton(cheatLabel()));
        }

        setContentView(root);
        goFullscreen();   // 必须在 setContentView 之后，decorView 才存在
        web.loadUrl(HOST + "index.html");
    }

    // ---------- 原生桥（转屏 / 设备信息） ----------

    /** 暴露给网页：window.__mxyShell */
    private class ShellBridge {

        @JavascriptInterface
        public void setDeviceOrientation(String value) {
            final boolean land = !"portrait".equalsIgnoreCase(value);
            runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    // 用固定方向而不是 SENSOR_*：SENSOR 会跟着手机翻转 180°，
                    // 游戏画面不跟着翻 → 上下颠倒。固定方向不会。
                    setRequestedOrientation(land
                            ? ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
                            : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
                    goFullscreen();
                }
            });
        }

        @JavascriptInterface
        public String getDeviceInfo() {
            // 让游戏的 dt() 判定成「真机 phone」→ 走系统转屏而不是 CSS 转 90°
            return "{\"platform\":\"android\",\"system\":\"Android " + Build.VERSION.RELEASE
                    + "\",\"model\":\"" + Build.MODEL.replace("\"", "") + "\",\"brand\":\""
                    + Build.BRAND.replace("\"", "") + "\"}";
        }

        @JavascriptInterface
        public String getSystemInfoSync() {
            return getDeviceInfo();
        }
    }

    @Override
    public void onConfigurationChanged(Configuration cfg) {
        super.onConfigurationChanged(cfg);
        // 转屏后 WebView 要重新按新宽高布局，否则画布尺寸还停在旧方向
        if (web != null) {
            web.requestLayout();
            web.post(new Runnable() {
                @Override
                public void run() {
                    if (web == null) return;
                    int w = web.getWidth(), h = web.getHeight();
                    web.evaluateJavascript(
                            "window.dispatchEvent(new Event('resize'));"
                                    + "try{document.documentElement.style.setProperty('--mxy-vw','"
                                    + w + "px');}catch(e){}", null);
                }
            });
        }
        goFullscreen();
    }

    /** 不需要 decorView 的窗口属性，onCreate 一开头就能调 */
    private void setupWindow() {
        Window w = getWindow();
        w.setStatusBarColor(Color.TRANSPARENT);
        w.setNavigationBarColor(Color.TRANSPARENT);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = w.getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            w.setAttributes(lp);
        }
        if (Build.VERSION.SDK_INT >= 30) {
            w.setDecorFitsSystemWindows(false);
        }
    }

    // ---------- 沉浸式 ----------

    /**
     * 真正隐藏系统栏。必须在 setContentView 之后（decorView 已创建）才能调，
     * 否则 Android 11+ 的 getInsetsController() 会 NPE，整个 Activity 直接崩。
     * 原来在 onCreate 里就调，所以一开就闪退 —— 这是踩过的坑，别改回去。
     */
    private void goFullscreen() {
        Window w = getWindow();
        if (w == null) return;
        View decor = w.getDecorView();
        if (decor == null) return;

        w.setStatusBarColor(Color.TRANSPARENT);
        w.setNavigationBarColor(Color.TRANSPARENT);

        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = w.getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            w.setAttributes(lp);
        }

        if (Build.VERSION.SDK_INT >= 30) {
            // 内容铺到系统栏下面，再让系统栏彻底隐藏（边缘滑动临时呼出）
            w.setDecorFitsSystemWindows(false);
            WindowInsetsController c = w.getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            w.setDecorFitsSystemWindows(false);
            decor.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) goFullscreen();
    }

    // ---------- 作弊按钮 ----------

    /** 读 assets/www/.cheat.js，没有就返回 null */
    private String loadCheat() {
        try {
            InputStream in = getAssets().open(ASSET_ROOT + ".cheat.js");
            BufferedReader r = new BufferedReader(new InputStreamReader(in, "utf-8"));
            StringBuilder sb = new StringBuilder();
            String line;
            while ((line = r.readLine()) != null) sb.append(line).append('\n');
            r.close();
            return sb.length() == 0 ? null : sb.toString();
        } catch (IOException e) {
            return null;
        }
    }

    private String cheatLabel() {
        // .cheat.js 第一行写 //@label 按钮文字
        String first = cheatJs.split("\n", 2)[0].trim();
        if (first.startsWith("//@label")) {
            return first.substring(7).trim();
        }
        return "+5000";
    }

    private Button buildCheatButton(String label) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        b.setTextColor(Color.WHITE);
        b.setMinWidth(0);
        b.setMinHeight(0);
        b.setMinimumWidth(0);
        b.setMinimumHeight(0);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(Color.parseColor("#7022D3EE"));
        bg.setCornerRadius(dp(14));
        b.setBackground(bg);
        b.setAlpha(0.55f);

        int px = (int) dp(7), py = (int) dp(2);
        b.setPadding(px, py, px, py);

        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.gravity = Gravity.TOP | Gravity.END;
        lp.topMargin = (int) dp(96);
        lp.rightMargin = (int) dp(8);
        b.setLayoutParams(lp);

        b.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                String js = cheatJs;
                if (js != null) web.evaluateJavascript(js, null);
            }
        });
        return b;
    }

    private float dp(float v) {
        return v * getResources().getDisplayMetrics().density;
    }

    // ---------- 资源映射 ----------

    /** 把 https://appassets.mxy.local/xxx 映射到 assets/www/xxx */
    private WebResourceResponse serve(String url) {
        if (url == null || !url.startsWith(HOST)) return null;
        String path = url.substring(HOST.length());
        int q = path.indexOf('?');
        if (q >= 0) path = path.substring(0, q);
        int h = path.indexOf('#');
        if (h >= 0) path = path.substring(0, h);
        if (path.isEmpty() || path.endsWith("/")) path = path + "index.html";
        if (path.startsWith("/")) path = path.substring(1);
        try {
            byte[] data = readAll(getAssets().open(ASSET_ROOT + path));
            String mime = guessMime(path);
            // 所有 html 都注入桥脚本（必须在页面自己的脚本之前跑）
            if (mime != null && mime.startsWith("text/html")) {
                data = injectBridge(data);
            }
            Map<String, String> headers = new HashMap<>();
            headers.put("Cache-Control", "no-store");
            headers.put("Access-Control-Allow-Origin", "*");
            return new WebResourceResponse(mime, null, 200, "OK", headers,
                    new ByteArrayInputStream(data));
        } catch (IOException e) {
            return new WebResourceResponse("text/plain", "utf-8", 404, "Not Found",
                    new HashMap<String, String>(), null);
        }
    }

    /** 把 BRIDGE_JS 塞进 html 的 <head> 最前面；找不到 head 就塞最前面 */
    private byte[] injectBridge(byte[] html) {
        try {
            String s = new String(html, "UTF-8");
            String tag = "<script>" + BRIDGE_JS + "</script>";
            int i = s.toLowerCase().indexOf("<head");
            int at = 0;
            if (i >= 0) {
                int gt = s.indexOf('>', i);
                at = gt >= 0 ? gt + 1 : i;
            }
            String out = s.substring(0, at) + tag + s.substring(at);
            return out.getBytes("UTF-8");
        } catch (Exception e) {
            return html;
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = in.read(buf)) > 0) bo.write(buf, 0, n);
        in.close();
        return bo.toByteArray();
    }

    private String guessMime(String path) {
        int dot = path.lastIndexOf('.');
        if (dot >= 0 && dot < path.length() - 1) {
            String ext = path.substring(dot + 1).toLowerCase();
            String m = MIME.get(ext);
            if (m != null) return m;
        }
        return "application/octet-stream";
    }

    // ---------- 生命周期 ----------

    @Override
    public boolean onKeyDown(int code, KeyEvent ev) {
        if (code == KeyEvent.KEYCODE_BACK) {
            // 先让游戏自己处理（多数游戏用它关弹窗），没处理再退回桌面
            web.evaluateJavascript(
                    "(function(){var e=new KeyboardEvent('keydown',{key:'Escape',code:'Escape',keyCode:27,which:27,bubbles:true}));"
                            + "document.dispatchEvent(e);return 1;})()", null);
            return true;
        }
        return super.onKeyDown(code, ev);
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (web != null) web.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (web != null) web.onResume();
        goFullscreen();
    }

    @Override
    protected void onDestroy() {
        if (web != null) {
            web.loadUrl("about:blank");
            web.destroy();
            web = null;
        }
        super.onDestroy();
    }
}
