import android.accessibilityservice.AccessibilityServiceInfo;
import android.app.ActivityOptions;
import android.app.PendingIntent;
import android.app.UiAutomation;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.hardware.input.InputManager;
import android.media.Image;
import android.media.ImageReader;
import android.os.Binder;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.util.SparseArray;
import android.view.Display;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityWindowInfo;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.PrintStream;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

public class VdTool {
    static Context ctx;
    static DisplayManager dm;
    static ImageReader ir;
    static VirtualDisplay vd;
    static Display disp;
    static int id = -1;
    static final int W = 720, H = 1600;   // 720x1600 @320dpi = 360x800dp，与主屏 dp 一致
    static PrintStream lf;

    static void log(String s) {
        System.err.println("[VdTool] " + s);
        System.err.flush();
        if (lf != null) { lf.println(s); lf.flush(); }
    }

    static void sleep(long ms) { try { Thread.sleep(ms); } catch (Exception e) {} }

    static int flag(String n) throws Exception {
        Field f = DisplayManager.class.getDeclaredField("VIRTUAL_DISPLAY_FLAG_" + n);
        f.setAccessible(true);
        return f.getInt(null);
    }

    static Context sysCtx() throws Exception {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Object th = at.getMethod("systemMain").invoke(null);
        return (Context) at.getMethod("getSystemContext").invoke(th);
    }

    static void writeText(String p, String s) throws Exception {
        if (!p.startsWith("/")) p = "/sdcard/MXY/" + p;   // app_process 的 cwd 是 /，相对路径要补
        File f = new File(p);
        if (f.getParentFile() != null) f.getParentFile().mkdirs();
        FileOutputStream fo = new FileOutputStream(f);
        fo.write(s.getBytes("UTF-8"));
        fo.close();
    }

    static String readText(String p) throws Exception {
        File f = new File(p);
        byte[] b = new byte[(int) f.length()];
        FileInputStream in = new FileInputStream(f);
        int off = 0;
        while (off < b.length) {
            int r = in.read(b, off, b.length - off);
            if (r < 0) break;
            off += r;
        }
        in.close();
        return new String(b, 0, off, "UTF-8");
    }

    // ---------- 输入注入 ----------
    static InputManager im;
    static Method setDisplayId;
    static Method injectIE;

    static void initInject() throws Exception {
        im = ctx.getSystemService(InputManager.class);
        setDisplayId = InputEvent.class.getDeclaredMethod("setDisplayId", int.class);
        setDisplayId.setAccessible(true);
        injectIE = InputManager.class.getMethod("injectInputEvent", InputEvent.class, int.class);
    }

    static void send(InputEvent ev, int waitMs) throws Exception {
        setDisplayId.invoke(ev, id);
        boolean ok = (Boolean) injectIE.invoke(im, ev, waitMs);
        if (ev instanceof MotionEvent) ((MotionEvent) ev).recycle();
        if (!ok) log("inject rejected");
        sleep(40);
    }

    static void tap(int x, int y) throws Exception {
        long down = SystemClock.uptimeMillis();
        MotionEvent e1 = MotionEvent.obtain(down, down, MotionEvent.ACTION_DOWN, x, y, 0);
        e1.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        send(e1, 2);
        long up = SystemClock.uptimeMillis();
        MotionEvent e2 = MotionEvent.obtain(down, up, MotionEvent.ACTION_UP, x, y, 0);
        e2.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        send(e2, 2);
        log("tap " + x + "," + y);
    }

    static void key(int code) throws Exception {
        long t = SystemClock.uptimeMillis();
        KeyEvent d = new KeyEvent(t, t, KeyEvent.ACTION_DOWN, code, 0);
        d.setSource(InputDevice.SOURCE_KEYBOARD);
        send(d, 2);
        long t2 = SystemClock.uptimeMillis();
        KeyEvent u = new KeyEvent(t, t2, KeyEvent.ACTION_UP, code, 0);
        u.setSource(InputDevice.SOURCE_KEYBOARD);
        send(u, 2);
        log("key " + code);
    }

    // ---------- 节点树（UiAutomation 反射注册） ----------
    static Object automation;
    static Object accManager;
    static Class<?> managerType, clientType;
    static IBinder accClient;
    static boolean wildTree;

    static void openTree(final String targetPkg) throws Exception {
        clientType = Class.forName("android.accessibilityservice.IAccessibilityServiceClient");
        managerType = Class.forName("android.view.accessibility.IAccessibilityManager");
        Object svc = Class.forName("android.os.ServiceManager")
            .getMethod("getService", String.class).invoke(null, Context.ACCESSIBILITY_SERVICE);
        accManager = Class.forName("android.view.accessibility.IAccessibilityManager$Stub")
            .getMethod("asInterface", IBinder.class).invoke(null, svc);
        final Binder token = new Binder();
        final Class<?> connType = Class.forName("android.app.IUiAutomationConnection");
        Object conn = Proxy.newProxyInstance(connType.getClassLoader(), new Class<?>[]{connType},
            new InvocationHandler() {
                public Object invoke(Object proxy, Method m, Object[] a) throws Throwable {
                    String n = m.getName();
                    if (n.equals("asBinder")) return token;
                    if (n.equals("connect")) { registerTree((IBinder) a[0], targetPkg, token); return null; }
                    if (n.equals("disconnect")) { unregisterTree(); return null; }
                    if (n.equals("toString")) return "MxyTree";
                    if (n.equals("hashCode")) return System.identityHashCode(proxy);
                    if (n.equals("equals")) return a != null && a.length == 1 && proxy == a[0];
                    throw new UnsupportedOperationException(n);
                }
            });
        Constructor<?> ctor = UiAutomation.class.getConstructor(Context.class, connType);
        automation = ctor.newInstance(ctx.createDisplayContext(disp), conn);
        Method cwt = UiAutomation.class.getMethod("connectWithTimeout", Integer.TYPE, Long.TYPE);
        cwt.invoke(automation, 1, 3000L);   // FLAG_DONT_SUPPRESS_ACCESSIBILITY_SERVICES
    }

    static void registerTree(IBinder client, String target, IBinder token) {
        try {
            accClient = client;
            AccessibilityServiceInfo info = new AccessibilityServiceInfo();
            info.packageNames = null;   // 设包名过滤会让虚拟屏窗口被滤掉，必须留空
            info.eventTypes = -1;   // TYPES_ALL_MASK
            info.feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC;
            info.flags = 64 | 2 | 16;  // RETRIEVE_INTERACTIVE_WINDOWS | INCLUDE_NOT_IMPORTANT_VIEWS | REPORT_VIEW_IDS
            AccessibilityServiceInfo.class.getMethod("setCapabilities", int.class).invoke(info, 1); // CAN_RETRIEVE_WINDOW_CONTENT
            int uid = ctx.getApplicationInfo().uid;
            int userId = (Integer) Class.forName("android.os.UserHandle")
                .getMethod("getUserId", int.class).invoke(null, uid);
            Method m = managerType.getMethod("registerUiTestAutomationService",
                IBinder.class, clientType, AccessibilityServiceInfo.class, int.class, int.class);
            m.invoke(accManager, token, client, info, userId, 1);
        } catch (Throwable t) {
            log("registerTree fail " + t);
        }
    }

    static void unregisterTree() {
        try {
            if (accManager != null && accClient != null)
                managerType.getMethod("unregisterUiTestAutomationService", clientType)
                    .invoke(accManager, accClient);
        } catch (Throwable t) { log("unreg fail " + t); }
        accClient = null;
    }

    static void closeTree() {
        try {
            if (automation != null)
                UiAutomation.class.getMethod("disconnect").invoke(automation);
        } catch (Throwable t) {}
        unregisterTree();
        automation = null;
    }

    static int walk(AccessibilityNodeInfo root, List<String> lines) {
        int count = 0;
        ArrayList<AccessibilityNodeInfo> stack = new ArrayList<>();
        stack.add(root);
        while (!stack.isEmpty()) {
            AccessibilityNodeInfo n = stack.remove(stack.size() - 1);
            if (n == null) continue;
            count++;
            CharSequence t = n.getText();
            CharSequence d = n.getContentDescription();
            if (n.isPassword() && t != null && t.length() > 0) t = "●●●";
            String label = t != null && t.length() > 0 ? t.toString()
                : (d != null ? d.toString() : "");
            boolean click = n.isClickable();
            Rect r = new Rect();
            n.getBoundsInScreen(r);
            if (r.width() > 0 && r.height() > 0 && (label.length() > 0 || click) && lines.size() < 400) {
                String clean = label.replace('\n', ' ').replace('\r', ' ').trim();
                if (clean.length() > 28) clean = clean.substring(0, 28) + "…";
                String cls = n.getClassName() == null ? "" : n.getClassName().toString();
                int dot = cls.lastIndexOf('.');
                if (dot >= 0) cls = cls.substring(dot + 1);
                StringBuilder line = new StringBuilder();
                line.append(clean.length() > 0 ? clean : "(无文字)");
                if (click) line.append(" · 可点");
                line.append(" (").append(r.centerX()).append(",").append(r.centerY()).append(")");
                line.append(" [").append(cls).append(" ").append(r.width()).append("x").append(r.height()).append("]");
                lines.add(line.toString());
            }
            int cc = n.getChildCount();
            for (int i = cc - 1; i >= 0; i--) {
                try {
                    AccessibilityNodeInfo c = n.getChild(i);
                    if (c != null) stack.add(c);
                } catch (Throwable ignore) {}
            }
        }
        return count;
    }

    static int dumpTree(String pkg, String outPath) throws Exception {
        openTree(pkg);
        List<String> lines = new ArrayList<>();
        int total = 0;
        try {
            List<AccessibilityNodeInfo> roots = new ArrayList<>();
            AccessibilityNodeInfo matched = null;
            for (int attempt = 0; attempt < 12 && matched == null; attempt++) {
                roots.clear();
                matched = null;
                try { UiAutomation.class.getMethod("clearCache").invoke(automation); } catch (Throwable ignore) {}
                SparseArray<?> all = null;
                try {
                    all = (SparseArray<?>) UiAutomation.class.getMethod("getWindowsOnAllDisplays").invoke(automation);
                } catch (Throwable t) { log("getWindowsOnAllDisplays fail " + t); }
                if (all != null) {
                    Object lst = all.get(id);
                    if (lst instanceof List) {
                        for (Object o : (List<?>) lst) {
                            AccessibilityWindowInfo w = (AccessibilityWindowInfo) o;
                            if (w.getType() != AccessibilityWindowInfo.TYPE_APPLICATION) continue;
                            AccessibilityNodeInfo root = (AccessibilityNodeInfo)
                                AccessibilityWindowInfo.class.getMethod("getRoot").invoke(w);
                            if (root == null) continue;
                            roots.add(root);
                            if (pkg != null && pkg.equals(String.valueOf(root.getPackageName()))) matched = root;
                        }
                    }
                }
                if (matched == null) sleep(400);
            }
            if (matched != null) {
                roots.clear();
                roots.add(matched);
            } else if (roots.isEmpty()) {
                AccessibilityNodeInfo r = (AccessibilityNodeInfo)
                    UiAutomation.class.getMethod("getRootInActiveWindow").invoke(automation);
                if (r != null) roots.add(r);
            }
            for (AccessibilityNodeInfo r : roots) total += walk(r, lines);
        } finally {
            closeTree();
        }
        StringBuilder sb = new StringBuilder();
        sb.append("# 虚拟屏 display=").append(id).append(" pkg=").append(pkg)
          .append("  全node=").append(total).append("  列出=").append(lines.size()).append("\n");
        for (String s : lines) sb.append(s).append('\n');
        writeText(outPath, sb.toString());
        return lines.size();
    }

    // ---------- 截图 ----------
    static void shot(String outPath) throws Exception {
        Image img = null;
        for (int i = 0; i < 20; i++) {
            img = ir.acquireLatestImage();
            if (img != null) break;
            sleep(200);
        }
        if (img == null) { log("no frame (主屏熄屏? App 没起来?)"); return; }
        Image.Plane pl = img.getPlanes()[0];
        ByteBuffer buf = pl.getBuffer();
        int rowStride = pl.getRowStride(), pixStride = pl.getPixelStride();
        Bitmap bmp = Bitmap.createBitmap(rowStride / pixStride, img.getHeight(), Bitmap.Config.ARGB_8888);
        bmp.copyPixelsFromBuffer(buf);
        if (bmp.getWidth() != W) bmp = Bitmap.createBitmap(bmp, 0, 0, W, H);
        img.close();
        try (FileOutputStream fo = new FileOutputStream(outPath)) {
            bmp.compress(Bitmap.CompressFormat.PNG, 100, fo);
        }
        log("saved " + outPath + " " + new File(outPath).length() + " bytes");
    }

    // ---------- 启动虚拟屏 + 拉 App ----------
    static void startVD(String pkg, long waitMs) throws Exception {
        int flags = flag("PUBLIC") | flag("OWN_CONTENT_ONLY") | flag("SUPPORTS_TOUCH")
            | flag("TRUSTED") | flag("OWN_FOCUS") | flag("STEAL_TOP_FOCUS_DISABLED");
        ir = ImageReader.newInstance(W, H, PixelFormat.RGBA_8888, 2);
        dm = ctx.getSystemService(DisplayManager.class);
        vd = dm.createVirtualDisplay("mxy-vd", W, H, 320, ir.getSurface(), flags);
        if (vd == null) throw new RuntimeException("createVirtualDisplay null");
        disp = vd.getDisplay();
        id = disp == null ? -1 : disp.getDisplayId();
        log("displayId=" + id);
        sleep(500);
        if (pkg != null && pkg.length() > 0 && !pkg.equals("-")) {
            Intent it = ctx.getPackageManager().getLaunchIntentForPackage(pkg);
            if (it == null) log("no launch intent: " + pkg);
            else {
                it.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_MULTIPLE_TASK);
                ActivityOptions opts = ActivityOptions.makeBasic();
                opts.setLaunchDisplayId(id);
                PendingIntent pi = PendingIntent.getActivity(ctx.createDisplayContext(disp), id, it,
                    PendingIntent.FLAG_ONE_SHOT | PendingIntent.FLAG_IMMUTABLE);
                pi.send(ctx, 0, null, null, null, null, opts.toBundle());
                log("launched " + pkg);
            }
        }
        sleep(waitMs);
        initInject();
    }

    // ---------- 常驻 serve ----------
    static String doCmd(String pkg, String dir, String c) throws Exception {
        String[] p = c.trim().split("\\s+");
        String op = p[0];
        if (op.equals("quit")) return "bye";
        if (op.equals("dump")) {
            String out = p.length > 1 ? p[1] : dir + "/tree.txt";
            int n = dumpTree(pkg, out);
            return "节点表 -> " + out + " (" + n + " 行)";
        }
        if (op.equals("shot")) { shot(p.length > 1 ? p[1] : dir + "/shot.png"); return "ok"; }
        if (op.equals("tap") && p.length >= 3) {
            tap(Integer.parseInt(p[1]), Integer.parseInt(p[2]));
            return "tap " + p[1] + "," + p[2];
        }
        if (op.equals("key") && p.length >= 2) { key(Integer.parseInt(p[1])); return "key " + p[1]; }
        if (op.equals("sleep") && p.length >= 2) { sleep(Long.parseLong(p[1])); return "slept"; }
        return "未知命令: " + c;
    }

    static void serve(String pkg, String dir) throws Exception {
        new File(dir).mkdirs();
        lf = new PrintStream(new FileOutputStream(dir + "/log.txt"), true, "UTF-8");
        startVD(pkg, 5000);
        writeText(dir + "/pid.txt", "" + android.os.Process.myPid());
        log("serve ready pid=" + android.os.Process.myPid());
        File cmdF = new File(dir + "/cmd");
        while (true) {
            if (cmdF.exists()) {
                String c = readText(dir + "/cmd").trim();
                cmdF.delete();
                String res;
                try { res = doCmd(pkg, dir, c); }
                catch (Throwable t) { res = "ERR " + t; log("cmd err [" + c + "] " + t); }
                writeText(dir + "/out.txt", res + "\n---END " + System.currentTimeMillis() + "---\n");
                if (c.equals("quit")) break;
            }
            sleep(150);
        }
        closeTree();
        vd.release();
        writeText(dir + "/pid.txt", "");
        log("serve exit");
    }

    public static void main(String[] args) throws Exception {
        if (Looper.myLooper() == null) Looper.prepareMainLooper();
        ctx = sysCtx();
        if (args.length >= 3 && args[0].equals("serve")) {
            serve(args[2], args[1]);
            return;
        }
        String pkg = args.length > 0 ? args[0] : "-";
        String outPath = args.length > 1 ? args[1] : "/sdcard/MXY/03-临时/vd.png";
        long waitMs = args.length > 2 ? Long.parseLong(args[2]) : 5000;
        startVD(pkg, waitMs);
        int i = 3;
        while (i < args.length) {
            String a = args[i];
            if (a.equals("tap") && i + 2 < args.length) {
                tap(Integer.parseInt(args[i + 1]), Integer.parseInt(args[i + 2]));
                i += 3;
            } else if (a.equals("key") && i + 1 < args.length) {
                key(Integer.parseInt(args[i + 1]));
                i += 2;
            } else if (a.equals("sleep") && i + 1 < args.length) {
                sleep(Long.parseLong(args[i + 1]));
                i += 2;
            } else if (a.equals("dump") && i + 1 < args.length) {
                int n = dumpTree(pkg, args[i + 1]);
                log("dump " + n + " -> " + args[i + 1]);
                i += 2;
            } else { i++; }
        }
        if (!outPath.equals("-")) shot(outPath);
        vd.release();
        log("done");
    }
}
