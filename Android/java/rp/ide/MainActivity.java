package rp.ide;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Base64;
import android.view.View;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Toast;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import javax.net.ssl.SSLSocketFactory;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * 编辑器的外壳。编辑器是用 rp 写的程序 ide/编辑器.rp，界面是 assets 中的网页；
 * 网页通过 call 启动编辑器和其他程序、使用手机的功能，通过全局对象 shell 得到它们的输出和各种通知。
 */
public final class MainActivity extends Activity implements Runner.Listener {
    private static final int IMPORT = 1;
    private static final int EXPORT = 2;
    private static final int EXPORT_APK = 3;
    private static final int DATA_LIMIT = 16 << 20;

    private WebView web;
    private Files files;
    private File resources;  // 应用自带的编辑器、插件、示例和文档
    private Runner runner;
    private Host host;
    private Container container;  // IDE 里的 Ubuntu 容器；构建时没有包含时 ready() 为 false
    private String pending = "";  // 正在选择文件时，导入到的目录或导出的文件
    private File pendingApk;  // 正在选择保存位置的导出应用

    @Override
    @SuppressLint({"SetJavaScriptEnabled", "AddJavascriptInterface"})
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (state != null) {
            pending = state.getString("pending", "");
            String apk = state.getString("pendingApk", "");
            pendingApk = apk.isEmpty() ? null : new File(apk);
        }
        web = new WebView(this);
        setContentView(web);
        try {
            files = new Files(new File(getFilesDir(), "程序"));
            host = new Host(this::showPage, (SSLSocketFactory) SSLSocketFactory.getDefault());
            resources = unpack();
        } catch (IOException error) {
            Toast.makeText(this, error.getMessage(), Toast.LENGTH_LONG).show();
            finish();
            return;
        }
        Map<String, String> environment = new HashMap<>();
        environment.put("HOME", files.root.getPath());
        environment.put("TMPDIR", getCacheDir().getPath());
        environment.put("RP_HOST", host.address());
        environment.put("XDG_CACHE_HOME", getCacheDir().getPath());
        prepareCompiler(environment);
        prepareContainer(environment);
        // 安装时从 APK 的 lib 目录解出，安卓只允许执行这里的程序。librpc-rp.so 是由自己编译的 rpc-rp，libLLVM.so 与它一起解出
        runner = new Runner(getApplicationInfo().nativeLibraryDir + "/librpc-rp.so", environment, this);

        web.getSettings().setJavaScriptEnabled(true);
        web.getSettings().setDomStorageEnabled(true);
        web.getSettings().setTextZoom(100);
        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                browse(request.getUrl().toString());
                return true;
            }
        });
        web.addJavascriptInterface(this, "android");  // 这里只显示 assets 中的网页
        web.loadUrl("file:///android_asset/index.html");
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putString("pending", pending);
    }

    @Override
    protected void onPause() {
        super.onPause();
        notify("notify", "save");
    }

    @Override
    protected void onDestroy() {
        if (runner != null) runner.close();
        try {
            if (host != null) host.close();
        } catch (IOException error) {
            // 正在退出
        }
        web.destroy();
        super.onDestroy();
    }

    @Override
    public void onBackPressed() {
        notify("notify", "back");  // 没有可以返回的，编辑器会请求 background
    }

    // ---- 通知网页 ----

    private static String script(String event, Object... arguments) {
        StringBuilder result = new StringBuilder("shell.").append(event).append('(');
        for (int i = 0; i < arguments.length; ++i) {
            if (i > 0) result.append(',');
            Object value = arguments[i];
            result.append(value instanceof String ? JSONObject.quote((String) value) : String.valueOf(value));
        }
        return result.append(')').toString();
    }

    private void notify(String event, Object... arguments) {
        runOnUiThread(() -> {
            if (!isDestroyed()) web.evaluateJavascript(script(event, arguments), null);
        });
    }

    @Override
    public void output(String name, String text) {
        CountDownLatch shown = new CountDownLatch(1);
        runOnUiThread(() -> {
            if (isDestroyed()) shown.countDown();
            else web.evaluateJavascript(script("output", name, text), value -> shown.countDown());
        });
        try {
            shown.await(5, TimeUnit.SECONDS);
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
        }
    }

    @Override
    public void exited(String name, int code, long milliseconds) {
        notify("exited", name, code, milliseconds);
    }

    // ---- 网页的请求 ----

    /** arguments 为 JSON 数组；结果为 {"value":…} 或 {"error":"原因"} */
    @JavascriptInterface
    public String call(String name, String arguments) throws JSONException {
        JSONObject result = new JSONObject();
        try {
            Object value = dispatch(name, new JSONArray(arguments));
            result.put("value", value == null ? JSONObject.NULL : value);
        } catch (IOException | RuntimeException error) {
            result.put("error", String.valueOf(error.getMessage()));
        }
        return result.toString();
    }

    private Object dispatch(String name, JSONArray arguments) throws IOException, JSONException {
        String first = arguments.optString(0);
        String second = arguments.optString(1);
        switch (name) {
            // 名字、目录、选项和各个文件，以 @ 开头的文件是应用自带的
            case "start": {
                List<String> command = new ArrayList<>();
                JSONArray options = arguments.getJSONArray(2);
                for (int i = 0; i < options.length(); ++i) command.add(options.getString(i));
                JSONArray sources = arguments.getJSONArray(3);
                for (int i = 0; i < sources.length(); ++i) {
                    String source = sources.getString(i);
                    command.add(source.startsWith("@") ? new File(resources, source.substring(1)).getPath() : source);
                }
                runner.start(first, files.at(second), command);
                return null;
            }
            case "send": runner.send(first, second); return null;
            case "end": runner.end(first); return null;
            case "stop": runner.stop(first); return null;
            case "home": return resources.getPath();
            case "write": files.write(first, second); return null;
            case "data": {
                File file = files.at(first);
                if (file.length() > DATA_LIMIT) throw new IOException("文件太大，不能显示");
                return "data:" + ShareProvider.typeOf(file.getName()) + ";base64," + Base64.encodeToString(Files.bytes(file), Base64.NO_WRAP);
            }
            case "import": {
                pending = first;
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                choose(intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true), IMPORT);
                return null;
            }
            case "export": {
                pending = first;
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
                choose(intent.setType("application/octet-stream").putExtra(Intent.EXTRA_TITLE, files.at(first).getName()), EXPORT);
                return null;
            }
            case "exportapk": exportApk(first, second); return null;
            case "share": share(files.at(first)); return null;
            case "view": view(files.at(first)); return null;
            case "browse": browse(first); return null;
            case "copy": {
                runOnUiThread(() -> getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("rp", first)));
                return null;
            }
            case "theme": {
                boolean dark = arguments.optBoolean(0);
                int color = Color.parseColor(second);
                runOnUiThread(() -> {
                    getWindow().setStatusBarColor(color);
                    web.setBackgroundColor(color);
                    getWindow().getDecorView().setSystemUiVisibility(dark ? 0 : View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
                });
                return null;
            }
            case "background": runOnUiThread(() -> moveTaskToBack(true)); return null;
            case "version": return version();
            case "container": {
                if (container == null) throw new IOException("这个构建没有包含 Ubuntu 容器");
                container.unpack(() -> getAssets().open("container.zip"), installed());
                return container.ready() ? "好" : "这个构建没有包含完整的 Ubuntu 容器";
            }
            case "exec": return exec(first);
            default: throw new IOException("未知的请求 " + name);
        }
    }

    private String version() throws IOException {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException error) {
            throw new IOException(error);
        }
    }

    /** 应用自带的文件要解出来，编译器才能读到。安装新版本之后重新解出 */
    /** 每次安装或更新后都不同 */
    private String installed() throws IOException {
        try {
            return String.valueOf(getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime);
        } catch (PackageManager.NameNotFoundException error) {
            throw new IOException(error);
        }
    }

    /** 在后台解压 Ubuntu 容器（container.zip；构建时没有包含时跳过，界面会提示）。它只是一个根文件系统，
     * 用 proot 在里面运行命令，见 Container 类。 */
    private void prepareContainer(Map<String, String> environment) {
        container = new Container(new File(getFilesDir(), "container"),
                new File(getApplicationInfo().nativeLibraryDir), files.root);
        container.describe(environment);
        String[] included;
        try {
            included = getAssets().list("");
        } catch (IOException error) {
            return;
        }
        if (!Arrays.asList(included).contains("container.zip")) return;
        Thread thread = new Thread(() -> {
            synchronized (Container.class) {  // 重新建立界面时，前一次可能还没有完成
                try {
                    container.unpack(() -> getAssets().open("container.zip"), installed());
                } catch (IOException error) {
                    runOnUiThread(() -> Toast.makeText(this, "不能解压 Ubuntu 容器：" + error.getMessage(), Toast.LENGTH_LONG).show());
                }
            }
        }, "rp-container");
        thread.start();
    }

    /** 在 Ubuntu 容器里运行命令（工作目录就是程序目录，自己通过“运行容器”菜单触发），输出由调用者显示 */
    private String exec(String command) {
        if (container == null || !container.ready()) {
            return "Ubuntu 容器还没有准备好（正在解压，或这个构建没有包含它）";
        }
        try {
            return container.run(command);
        } catch (IOException error) {
            return "在容器里运行失败：" + error.getMessage();
        }
    }

    /** 在后台解压 C++ 编译器。构建时没有包含它时，不能使用 extern "cpp" */
    private void prepareCompiler(Map<String, String> environment) {
        String archive = null;
        String chosen = null;
        try {
            List<String> included = Arrays.asList(getAssets().list("gcc"));
            for (String abi : Build.SUPPORTED_ABIS) {  // 安装程序同样选择第一个包含的架构
                if (archive == null && included.contains(abi + ".zip")) {
                    archive = "gcc/" + abi + ".zip";
                    chosen = abi;
                }
            }
        } catch (IOException error) {
            // 没有包含
        }
        if (archive == null) return;
        String path = archive;
        Compiler compiler = new Compiler(new File(getFilesDir(), "gcc"), new File(getApplicationInfo().nativeLibraryDir));
        compiler.describe(environment, chosen);
        Thread thread = new Thread(() -> {
            synchronized (Compiler.class) {  // 重新建立界面时，前一次可能还没有完成
                try {
                    compiler.unpack(() -> getAssets().open(path), installed(), (target, place) -> {
                        try {
                            Os.symlink(target, place);
                        } catch (ErrnoException error) {
                            throw new IOException(error);
                        }
                    });
                } catch (IOException error) {
                    runOnUiThread(() -> Toast.makeText(this, "不能解压 C++ 编译器：" + error.getMessage(), Toast.LENGTH_LONG).show());
                }
            }
        }, "rp-gcc");
        thread.start();
    }

    private File unpack() throws IOException {
        File directory = new File(getFilesDir(), "资源");
        String installed = installed();
        File done = new File(directory, "完成");
        if (done.exists() && new String(Files.bytes(done), StandardCharsets.UTF_8).equals(installed)) return directory;
        done.delete();
        for (String part : new String[] {"ide", "插件", "示例", "docs"}) {
            File target = new File(directory, part);
            target.mkdirs();
            for (String name : getAssets().list(part)) {
                try (InputStream input = getAssets().open(part + "/" + name); OutputStream output = new FileOutputStream(new File(target, name))) {
                    Files.copy(input, output);
                }
            }
        }
        try (OutputStream output = new FileOutputStream(done)) {
            output.write(installed.getBytes(StandardCharsets.UTF_8));
        }
        return directory;
    }

    // ---- 其他应用 ----

    private void choose(Intent intent, int request) {
        runOnUiThread(() -> {
            try {
                startActivityForResult(intent, request);
            } catch (ActivityNotFoundException error) {
                notify("message", "系统中没有可以选择文件的应用");
            }
        });
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null) return;
        String target = pending;
        new Thread(() -> {
            try {
                if (request == EXPORT) {
                    try (OutputStream output = getContentResolver().openOutputStream(data.getData(), "wt")) {
                        output.write(Files.bytes(files.at(target)));
                    }
                    notify("message", "已导出");
                    return;
                }
                if (request == EXPORT_APK) {
                    if (pendingApk == null || !pendingApk.exists()) throw new IOException("导出的 APK 不见了");
                    try (OutputStream output = getContentResolver().openOutputStream(data.getData(), "wt")) {
                        output.write(Files.bytes(pendingApk));
                    }
                    notify("message", "已导出。用文件管理打开这个 APK 即可安装");
                    return;
                }
                JSONArray added = new JSONArray();
                ClipData several = data.getClipData();
                if (several == null) added.put(receive(target, data.getData()));
                for (int i = 0; several != null && i < several.getItemCount(); ++i) {
                    added.put(receive(target, several.getItemAt(i).getUri()));
                }
                notify("notify", "imported", new JSONObject().put("paths", added));
            } catch (IOException | JSONException | RuntimeException error) {
                notify("message", (request == IMPORT ? "无法导入：" : "无法导出：") + error.getMessage());
            }
        }).start();
    }

    private String receive(String directory, Uri uri) throws IOException {
        String name = null;
        try (Cursor cursor = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) name = cursor.getString(0);
        }
        try (InputStream input = getContentResolver().openInputStream(uri)) {
            if (input == null) throw new IOException("无法读取文件");
            return files.add(directory, name == null || name.isEmpty() ? "导入的文件" : name, input);
        }
    }

    /** 把编出的程序打成独立 APK 并让用户选保存位置。打包在后台做，签名密钥留在应用里 */
    private void exportApk(String program, String label) {
        String name = label.replaceAll("[\\\\/:*?\"<>|]", "_").trim();
        if (name.isEmpty()) name = "rp";
        final String title = name;
        new Thread(() -> {
            try {
                File so = files.at(program);
                File runner = new File(getApplicationInfo().nativeLibraryDir, "librprun.so");
                if (!runner.exists()) throw new IOException("这个应用里没有可导出的执行器，构建时缺少 rprun");
                byte[] template;
                try (InputStream input = getAssets().open("app.zip"); ByteArrayOutputStream out = new ByteArrayOutputStream()) {
                    Files.copy(input, out);
                    template = out.toByteArray();
                }
                ApkSigner.SigningKey key = ApkSigner.loadOrCreate(new File(getFilesDir(), "导出签名.key"));
                byte[] apk = ApkBuilder.build(template, runner, so, so.getParentFile(), Build.SUPPORTED_ABIS[0], title, key);
                File out = new File(getCacheDir(), "导出应用.apk");
                try (FileOutputStream output = new FileOutputStream(out)) {
                    output.write(apk);
                }
                pendingApk = out;
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
                choose(intent.setType("application/vnd.android.package-archive").putExtra(Intent.EXTRA_TITLE, title + ".apk"), EXPORT_APK);
            } catch (IOException | RuntimeException error) {
                notify("message", "导出 APK 失败：" + error.getMessage());
            }
        }, "rp-export").start();
    }

    private void share(File file) {
        Uri uri = ShareProvider.uriOf(this, files.root, file);
        Intent intent = new Intent(Intent.ACTION_SEND).setType(ShareProvider.typeOf(file.getName()))
                .putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        intent.setClipData(ClipData.newRawUri(null, uri));  // 使授权传给选中的应用
        runOnUiThread(() -> startActivity(Intent.createChooser(intent, "分享 " + file.getName())));
    }

    /** 用能够打开它的应用打开，如用表格应用打开 xlsx */
    private void view(File file) {
        Uri uri = ShareProvider.uriOf(this, files.root, file);
        Intent intent = new Intent(Intent.ACTION_VIEW).setDataAndType(uri, ShareProvider.typeOf(file.getName()))
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        runOnUiThread(() -> {
            try {
                startActivity(intent);
            } catch (ActivityNotFoundException error) {
                notify("message", "没有能够打开 " + file.getName() + " 的应用，可以分享或导出它");
            }
        });
    }

    private void browse(String url) {
        runOnUiThread(() -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
            } catch (ActivityNotFoundException error) {
                notify("message", "没有可以打开这个网址的应用");
            }
        });
    }

    /** rp 程序要打开网页，如 show(界面) */
    private void showPage(String url) {
        runOnUiThread(() -> startActivity(new Intent(this, PageActivity.class).putExtra("url", url)));
    }
}
