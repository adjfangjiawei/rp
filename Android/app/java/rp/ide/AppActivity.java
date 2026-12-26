package rp.ide;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.text.InputType;
import android.util.TypedValue;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.Reader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import javax.net.ssl.SSLSocketFactory;

/**
 * 导出的独立应用的外壳：启动 librprun.so 执行编入的程序（lib/<架构>/librpapp.so），
 * 输出显示在下面的控制台里，输入框送到程序的 input。程序用 show(界面) 时与编辑器里一样打开一个网页页；
 * 程序的数据文件（打包时带入的 assets/data）第一次运行时解到程序目录，之后留在那里。
 */
public final class AppActivity extends Activity {
    private Files files;
    private Host host;
    private Process process;
    private TextView output;
    private ScrollView scroll;
    private EditText input;
    private Button send;
    private final ExecutorService writer = Executors.newSingleThreadExecutor(work -> {
        Thread thread = new Thread(work, "rp-app-input");
        thread.setDaemon(true);
        return thread;
    });

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout column = new LinearLayout(this);
        column.setOrientation(LinearLayout.VERTICAL);
        scroll = new ScrollView(this);
        output = new TextView(this);
        output.setTypeface(android.graphics.Typeface.MONOSPACE);
        output.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        output.setTextIsSelectable(true);
        output.setPadding(24, 24, 24, 24);
        scroll.addView(output, new ScrollView.LayoutParams(
                ScrollView.LayoutParams.MATCH_PARENT, ScrollView.LayoutParams.WRAP_CONTENT));
        column.addView(scroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        input = new EditText(this);
        input.setSingleLine(true);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setHint("输入一行");
        input.setImeOptions(EditorInfo.IME_ACTION_SEND);
        input.setOnEditorActionListener((view, action, event) -> {
            if (action == EditorInfo.IME_ACTION_SEND) {
                sendLine();
                return true;
            }
            return false;
        });
        row.addView(input, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1));
        send = new Button(this);
        send.setText("发送");
        send.setOnClickListener(view -> sendLine());
        row.addView(send);
        Button end = new Button(this);
        end.setText("结束输入");
        end.setOnClickListener(view -> {
            writer.execute(() -> {
                try {
                    process.getOutputStream().close();
                } catch (IOException | NullPointerException error) {
                    // 已经结束
                }
            });
            input.setEnabled(false);
            send.setEnabled(false);
        });
        row.addView(end);
        column.addView(row);
        setContentView(column);

        try {
            files = new Files(new File(getFilesDir(), "程序"));
            host = new Host(url -> startActivity(new Intent(this, PageActivity.class).putExtra("url", url)),
                    (SSLSocketFactory) SSLSocketFactory.getDefault());
        } catch (IOException error) {
            show("不能打开程序目录：" + error.getMessage() + "\n");
            return;
        }
        Thread thread = new Thread(() -> {
            try {
                unpackData();
                startProgram();
            } catch (IOException error) {
                show("启动失败：" + error.getMessage() + "\n");
            }
        }, "rp-app-start");
        thread.setDaemon(true);
        thread.start();
    }

    private void startProgram() throws IOException {
        Map<String, String> environment = new HashMap<>();
        environment.put("HOME", files.root.getPath());
        environment.put("TMPDIR", getCacheDir().getPath());
        environment.put("XDG_CACHE_HOME", getCacheDir().getPath());
        environment.put("RP_HOST", host.address());
        String directory = getApplicationInfo().nativeLibraryDir;
        ProcessBuilder builder = new ProcessBuilder(directory + "/librprun.so", directory + "/librpapp.so")
                .directory(files.root)
                .redirectErrorStream(true);
        builder.environment().putAll(environment);
        process = builder.start();
        Thread reader = new Thread(() -> {
            try (Reader stream = new InputStreamReader(process.getInputStream(), StandardCharsets.UTF_8)) {
                char[] buffer = new char[16384];
                for (int count; (count = stream.read(buffer)) > 0; ) show(new String(buffer, 0, count));
            } catch (IOException error) {
                // 进程已结束
            }
            int code;
            while (true) {
                try {
                    code = process.waitFor();
                    break;
                } catch (InterruptedException error) {
                    // 继续等
                }
            }
            final int exitCode = code;
            runOnUiThread(() -> {
                show(exitCode == 0 ? "\n程序结束\n" : "\n程序结束，退出码 " + exitCode + "\n");
                input.setEnabled(false);
                send.setEnabled(false);
            });
        }, "rp-app-output");
        reader.setDaemon(true);
        reader.start();
    }

    private void sendLine() {
        String text = input.getText().toString();
        input.setText("");
        show(text + "\n");
        writer.execute(() -> {
            try {
                OutputStream stdin = process.getOutputStream();
                stdin.write((text + "\n").getBytes(StandardCharsets.UTF_8));
                stdin.flush();
            } catch (IOException | NullPointerException error) {
                // 程序已经结束
            }
        });
    }

    private void show(String text) {
        runOnUiThread(() -> {
            if (isDestroyed()) return;
            String all = output.getText().toString() + text;
            if (all.length() > 200000) all = all.substring(all.length() - 200000);
            output.setText(all);
            scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
        });
    }

    private void unpackData() throws IOException {
        File marker = new File(files.root, ".导出的程序数据");
        if (marker.exists()) return;
        copyAssets("data", files.root);
        try (FileOutputStream out = new FileOutputStream(marker)) {
            out.write(1);
        }
    }

    private void copyAssets(String path, File target) throws IOException {
        String[] names = getAssets().list(path);
        if (names == null) return;
        for (String name : names) {
            String child = path + "/" + name;
            File out = new File(target, name);
            String[] grand = getAssets().list(child);
            if (grand != null && grand.length > 0) {
                out.mkdirs();
                copyAssets(child, out);
            } else {
                try (InputStream input = getAssets().open(child); OutputStream output = new FileOutputStream(out)) {
                    Files.copy(input, output);
                }
            }
        }
    }

    @Override
    protected void onDestroy() {
        if (process != null) process.destroy();
        writer.shutdownNow();
        try {
            if (host != null) host.close();
        } catch (IOException error) {
            // 正在退出
        }
        super.onDestroy();
    }

    @Override
    public void onBackPressed() {
        finish();
    }
}
