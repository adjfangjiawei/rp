package rp.ide;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * 供 extern "cpp" 使用的 g++，以及把编译出的 rp 程序链接成 .so 的 ld，由 Android/gcc/build.sh 编译。安卓只允许执行安装时从 APK 的 lib 目录解出的程序，
 * 所以可执行文件在那里，头文件和库解压到数据目录，再按 g++ 要求的位置建立指向可执行文件的符号链接。
 */
final class Compiler {
    interface Linker {
        void link(String target, String path) throws IOException;
    }

    interface Source {
        InputStream open() throws IOException;
    }

    private final File directory;
    private final File programs;

    Compiler(File directory, File programs) {
        this.directory = directory;
        this.programs = programs;
    }

    /** 这时还不必解压完，rp 编译 C++ 时会等待 */
    void describe(Map<String, String> environment) {
        describe(environment, null);
    }

    /** abi 是安装的架构，没有时只设置 g++。ld 也在解压后的目录中，编译程序时由后端等它出现并执行它 */
    void describe(Map<String, String> environment, String abi) {
        environment.put("RP_CXX", new File(directory, "bin/g++").getPath());
        // 否则 g++ 会从符号链接指向的位置寻找其他文件
        environment.put("RP_CXXFLAGS", "-no-canonical-prefixes");
        environment.put("RP_CXX_WAIT", "1");
        String triple = tripleOf(abi);
        if (triple != null) {
            environment.put("RP_LD", new File(directory, triple + "/bin/ld").getPath());
            environment.put("RP_LD_WAIT", "1");
        }
    }

    private static String tripleOf(String abi) {
        if (abi == null) return null;
        switch (abi) {
            case "arm64-v8a": return "aarch64-linux-android";
            case "armeabi-v7a": return "arm-linux-androideabi";
            case "x86_64": return "x86_64-linux-android";
            default: return null;
        }
    }

    /** installed 每次安装都不同；与上次解压时相同就不再解压 */
    void unpack(Source source, String installed, Linker linker) throws IOException {
        File done = new File(directory, "完成");
        if (done.exists() && new String(Files.bytes(done), StandardCharsets.UTF_8).equals(installed)) return;
        File old = new File(directory.getPath() + ".old");
        File fresh = new File(directory.getPath() + ".new");
        remove(old);
        directory.renameTo(old);
        remove(fresh);
        remove(old);
        try (ZipInputStream input = new ZipInputStream(source.open())) {
            for (ZipEntry entry; (entry = input.getNextEntry()) != null; ) {
                File target = new File(fresh, entry.getName());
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
        String links = new String(Files.bytes(new File(fresh, "链接.txt")), StandardCharsets.UTF_8);
        for (String line : links.split("\n")) {
            int space = line.lastIndexOf(' ');
            if (space < 0) continue;
            File place = new File(fresh, line.substring(0, space));
            place.getParentFile().mkdirs();
            linker.link(new File(programs, line.substring(space + 1)).getPath(), place.getPath());
        }
        try (OutputStream output = new FileOutputStream(new File(fresh, "完成"))) {
            output.write(installed.getBytes(StandardCharsets.UTF_8));
        }
        if (!fresh.renameTo(directory)) throw new IOException("不能写入 " + directory);
    }

    private static void remove(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) remove(child);
        }
        file.delete();  // 符号链接本身，指向的都是文件
    }
}
