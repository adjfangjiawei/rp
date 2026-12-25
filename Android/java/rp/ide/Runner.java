package rp.ide;

import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.Reader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * 执行 rp 程序：编辑器本身、它的插件、检查和用户的程序。各是一个有名字的进程，因此可以随时停止，出错时互不影响。
 * 执行的是 librpc-rp.so（用 rp 写的 rpc-rp，带有 LLVM）：它把程序编译成机器码后执行，相同的程序结果留在缓存中，不必重新编译。
 */
final class Runner {
    interface Listener {
        /** 处理完才返回，这样输出过快时程序会停下来等待 */
        void output(String name, String text);

        void exited(String name, int code, long milliseconds);
    }

    /** 写入在单独的线程中依次进行：程序正忙时不必等它，否则它也在等界面显示输出时会互相等待 */
    private static final class Running {
        final Process process;
        final ExecutorService writer = Executors.newSingleThreadExecutor(work -> daemon(work, "rp-input"));

        Running(Process process) {
            this.process = process;
        }
    }

    private final String program;
    private final Map<String, String> environment;
    private final Listener listener;
    private final Map<String, Running> running = new HashMap<>();

    Runner(String program, Map<String, String> environment, Listener listener) {
        this.program = program;
        this.environment = environment;
        this.listener = listener;
    }

    private static Thread daemon(Runnable work, String name) {
        Thread thread = new Thread(work, name);
        thread.setDaemon(true);
        return thread;
    }

    synchronized void start(String name, File directory, List<String> arguments) throws IOException {
        if (running.containsKey(name)) throw new IOException(name + " 已经在运行");
        List<String> command = new ArrayList<>();
        command.add(program);  // rpc-rp 不必加 --interpret：它没有解释器，运行即编译后执行（--check、--emit-llvm 等也可直接用）
        command.addAll(arguments);
        ProcessBuilder builder = new ProcessBuilder(command).directory(directory).redirectErrorStream(true);
        builder.environment().putAll(environment);
        long begin = System.nanoTime();
        Running started = new Running(builder.start());
        running.put(name, started);
        daemon(() -> {
            read(name, started.process);
            int code = wait(started.process);
            started.writer.shutdown();
            synchronized (this) {
                running.remove(name);
            }
            listener.exited(name, code, (System.nanoTime() - begin) / 1000000);
        }, "rp-output").start();
    }

    private void read(String name, Process process) {
        try (Reader reader = new InputStreamReader(process.getInputStream(), StandardCharsets.UTF_8)) {
            char[] buffer = new char[16384];
            for (int count; (count = reader.read(buffer)) > 0; ) listener.output(name, new String(buffer, 0, count));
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

    private interface Action {
        void run(OutputStream input) throws IOException;
    }

    private synchronized void write(String name, Action action) throws IOException {
        Running target = running.get(name);
        if (target == null || target.writer.isShutdown()) throw new IOException("程序已经结束");
        target.writer.execute(() -> {
            try {
                action.run(target.process.getOutputStream());
            } catch (IOException error) {
                // 程序刚刚结束，或不再读取输入
            }
        });
    }

    /** 送到程序的 input */
    void send(String name, String text) throws IOException {
        write(name, input -> {
            input.write(text.getBytes(StandardCharsets.UTF_8));
            input.flush();
        });
    }

    /** 不再有输入 */
    void end(String name) throws IOException {
        write(name, OutputStream::close);
    }

    synchronized void stop(String name) {
        Running target = running.get(name);
        if (target != null) target.process.destroy();
    }

    synchronized void close() {
        for (Running target : running.values()) target.process.destroy();
    }
}
