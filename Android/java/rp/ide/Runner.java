package rp.ide;

import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;

/** 用单独的进程执行 rp 程序，因此可以随时停止，出错时也不影响编辑器。同时只执行一个程序。 */
final class Runner {
    interface Listener {
        /** 处理完才返回，这样输出过快时程序会停下来等待 */
        void output(String text);

        void exited(int code, long milliseconds);
    }

    private final String interpreter;
    private final Map<String, String> environment;
    private Process process;

    Runner(String interpreter, Map<String, String> environment) {
        this.interpreter = interpreter;
        this.environment = environment;
    }

    private Process launch(File source, String option) throws IOException {
        List<String> command = new ArrayList<>();
        Collections.addAll(command, interpreter, option, source.getName());
        ProcessBuilder builder = new ProcessBuilder(command).directory(source.getParentFile()).redirectErrorStream(true);
        builder.environment().putAll(environment);
        return builder.start();
    }

    synchronized void run(File source, Listener listener) throws IOException {
        if (process != null) throw new IOException("已有程序在运行");
        if (source.getName().startsWith("-")) throw new IOException("文件名不能以 - 开头");
        final Process started = process = launch(source, "--live");
        final long begin = System.nanoTime();
        Thread thread = new Thread(() -> {
            read(started, listener);
            int code = wait(started);
            synchronized (this) {
                process = null;
            }
            listener.exited(code, (System.nanoTime() - begin) / 1000000);
        }, "rp-output");
        thread.setDaemon(true);
        thread.start();
    }

    private static void read(Process process, Listener listener) {
        try (Reader reader = new InputStreamReader(process.getInputStream(), StandardCharsets.UTF_8)) {
            char[] buffer = new char[16384];
            for (int count; (count = reader.read(buffer)) > 0; ) listener.output(new String(buffer, 0, count));
        } catch (IOException error) {
            // 进程已被停止
        }
    }

    private static int wait(Process process) {
        while (true) {
            try {
                return process.waitFor();
            } catch (InterruptedException error) {
                // 继续等待
            }
        }
    }

    /** 送到程序的 input */
    synchronized void send(String text) throws IOException {
        if (process == null) throw new IOException("程序已经结束");
        OutputStream input = process.getOutputStream();
        input.write(text.getBytes(StandardCharsets.UTF_8));
        input.flush();
    }

    /** 不再有输入 */
    synchronized void end() throws IOException {
        if (process != null) process.getOutputStream().close();
    }

    synchronized void stop() {
        if (process != null) process.destroy();
    }

    /** 只检查语法，没有错误时返回空字符串 */
    String check(File source) throws IOException {
        StringBuilder result = new StringBuilder();
        Process checking = launch(source, "--check");
        checking.getOutputStream().close();
        try (Reader reader = new InputStreamReader(checking.getInputStream(), StandardCharsets.UTF_8)) {
            char[] buffer = new char[4096];
            for (int count; (count = reader.read(buffer)) > 0; ) result.append(buffer, 0, count);
        }
        wait(checking);
        return result.toString();
    }
}
