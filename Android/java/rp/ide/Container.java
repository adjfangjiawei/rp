package rp.ide;

import android.system.ErrnoException;
import android.system.Os;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * IDE 里的 Ubuntu 容器：rootfs 由 Android/container/build.sh 打包（Ubuntu base 的文件、可执行权限表和符号链接表），
 * proot 随 APK 装在 lib 目录（libproot.so，安卓只允许执行那里解出的程序）。第一次使用时在后台解压到数据目录，
 * 之后用 proot 在其中运行命令，工作目录是用户程序所在的目录，映射为容器里的 /work。
 *
 * 注意：安卓 10 以上在 targetSdkVersion>=29 时禁止执行数据目录里的文件，IDE 的清单因此用 28，
 * 否则容器里的 /bin/sh 等不可执行（这也是 Termux 的做法）。
 */
final class Container {
    interface Source {
        InputStream open() throws IOException;
    }

    private final File directory;  // files/container，里面有 rootfs 和完成标记
    private final File programs;   // nativeLibraryDir，里面有 libproot.so
    private final File work;       // 用户文件目录，映射到容器里的 /work

    Container(File directory, File programs, File work) {
        this.directory = directory;
        this.programs = programs;
        this.work = work;
    }

    File rootfs() {
        return new File(directory, "rootfs");
    }

    boolean ready() {
        return new File(directory, "完成").exists() && new File(rootfs(), "bin/sh").exists()
                && new File(programs, "libproot.so").exists();
    }

    /** 告诉后端容器在哪（以后在容器里编译运行程序时用；现在先供界面和命令使用） */
    void describe(Map<String, String> environment) {
        environment.put("RP_PROOT", new File(programs, "libproot.so").getPath());
        environment.put("RP_CONTAINER_ROOTFS", rootfs().getPath());
        environment.put("RP_CONTAINER_WAIT", "1");
    }

    /** 与 Compiler.unpack 相同：每次安装都不同，相同就不再解压；解压时先写到 .new 再换过去 */
    void unpack(Source source, String installed) throws IOException {
        File done = new File(directory, "完成");
        if (done.exists() && new String(Files.bytes(done), StandardCharsets.UTF_8).equals(installed) && ready()) return;
        File fresh = new File(directory.getPath() + ".new");
        remove(fresh);
        File root = new File(fresh, "rootfs");
        try (ZipInputStream input = new ZipInputStream(source.open())) {
            for (ZipEntry entry; (entry = input.getNextEntry()) != null; ) {
                String name = entry.getName();
                if (name.equals("links.txt") || name.equals("modes.txt")) {
                    try (OutputStream output = new FileOutputStream(new File(fresh, name))) {
                        Files.copy(input, output);
                    }
                    continue;
                }
                File target = new File(root, name);
                if (!target.getCanonicalPath().startsWith(root.getCanonicalPath() + File.separator)) continue;
                if (entry.isDirectory()) {
                    target.mkdirs();
                    continue;
                }
                target.getParentFile().mkdirs();
                try (OutputStream output = new FileOutputStream(target)) {
                    Files.copy(input, output);
                }
            }
        }
        applyModes(fresh);
        applyLinks(fresh, root);
        File old = new File(directory.getPath() + ".old");
        remove(old);
        directory.renameTo(old);
        remove(old);
        if (!fresh.renameTo(directory)) throw new IOException("不能建立容器目录");
        try (OutputStream output = new FileOutputStream(new File(directory, "完成"))) {
            output.write(installed.getBytes(StandardCharsets.UTF_8));
        }
    }

    // modes.txt 每行：相对路径 + 制表符 + 八进制权限（打包时生成），解压后逐个设上
    private static void applyModes(File fresh) throws IOException {
        File modes = new File(fresh, "modes.txt");
        if (!modes.exists()) return;
        File root = new File(fresh, "rootfs");
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(new java.io.FileInputStream(modes), StandardCharsets.UTF_8))) {
            for (String line; (line = reader.readLine()) != null; ) {
                int at = line.lastIndexOf('\t');
                if (at < 0) continue;
                try {
                    Os.chmod(new File(root, line.substring(0, at)).getPath(), Integer.parseInt(line.substring(at + 1), 8));
                } catch (ErrnoException ignored) {
                    // 个别文件设不上不影响其余文件
                }
            }
        }
    }

    // links.txt 每行：相对路径 + 制表符 + 链接目标（打包时生成），解压后建符号链接
    private static void applyLinks(File fresh, File root) throws IOException {
        File links = new File(fresh, "links.txt");
        if (!links.exists()) return;
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(new java.io.FileInputStream(links), StandardCharsets.UTF_8))) {
            for (String line; (line = reader.readLine()) != null; ) {
                int at = line.lastIndexOf('\t');
                if (at < 0) continue;
                File target = new File(root, line.substring(0, at));
                remove(target);
                target.getParentFile().mkdirs();
                try {
                    Os.symlink(line.substring(at + 1), target.getPath());
                } catch (ErrnoException ignored) {
                    // 链接建不上时其余文件照样可用
                }
            }
        }
    }

    private static void remove(File file) throws IOException {
        if (!file.exists()) return;
        if (file.isDirectory()) {
            File[] children = file.listFiles();
            if (children != null) for (File child : children) remove(child);
        }
        if (!file.delete()) throw new IOException("不能删除 " + file);
    }

    /** 在容器里运行一条命令（工作目录是 /work，即用户文件目录），返回全部输出，最多等两分钟 */
    String run(String command) throws IOException {
        if (!ready()) throw new IOException("Ubuntu 容器还在解压，或这个构建没有包含它");
        List<String> program = new ArrayList<>();
        program.add(new File(programs, "libproot.so").getPath());
        program.add("-0");  // 在容器里假装是 root，这样 apt 等命令不会因为权限不足直接拒绝执行
        program.add("-r");
        program.add(rootfs().getPath());
        program.add("-b");
        program.add("/dev");
        program.add("-b");
        program.add("/proc");
        program.add("-b");
        program.add(work.getPath() + ":/work");
        program.add("-w");
        program.add("/work");
        program.add("/bin/sh");
        program.add("-c");
        program.add(command);
        ProcessBuilder builder = new ProcessBuilder(program).directory(work).redirectErrorStream(true);
        builder.environment().put("PROOT_NO_SECCOMP", "1");  // 安卓上用 seccomp 时 ptrace 容易失败
        builder.environment().put("HOME", "/root");
        builder.environment().put("TERM", "xterm");
        Process process = builder.start();
        ByteArrayOutputStream collected = new ByteArrayOutputStream();
        Thread reader = new Thread(() -> {
            byte[] buffer = new byte[8192];
            try {
                for (int count; (count = process.getInputStream().read(buffer)) > 0; ) collected.write(buffer, 0, count);
            } catch (IOException ignored) {
                // 进程结束时
            }
        }, "rp-container-output");
        reader.setDaemon(true);
        reader.start();
        try {
            if (!process.waitFor(2, TimeUnit.MINUTES)) {
                process.destroyForcibly();
                throw new IOException("命令超时（两分钟）");
            }
        } catch (InterruptedException error) {
            process.destroyForcibly();
            Thread.currentThread().interrupt();
            throw new IOException("命令被中断");
        }
        try {
            reader.join(1000);
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
        }
        return new String(collected.toByteArray(), StandardCharsets.UTF_8);
    }
}
