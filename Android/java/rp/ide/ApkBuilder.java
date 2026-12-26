package rp.ide;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * 把编译出的程序打包成独立 APK：在构建时准备好的应用模板（assets/app.zip，含二进制清单、二进制资源和外壳的 classes.dex）里
 * 换上程序自己的清单（应用名与包名仍是模板里定长的占位符，原地替换，不改变偏移），
 * 加上执行器 librprun.so、程序的 librpapp.so 和程序目录里的数据文件，最后签名。
 * 程序 .so 里已编入全部 rp 代码与 extern "cpp" 代码，运行时不需要任何编译器。
 */
final class ApkBuilder {
    // 与 Android/app/AndroidManifest.xml 的占位符一致，长度不能改
    static final String PACKAGE_PLACEHOLDER = "rp.app.o000000000000000";
    static final String LABEL_PLACEHOLDER = "应用名占位符0000000000";
    private static final long DATA_LIMIT = 64L << 20;

    /** 包名由应用名决定：同名应用再次导出仍是同一个包，可以覆盖安装 */
    static String packageOf(String label) throws IOException {
        try {
            byte[] hash = MessageDigest.getInstance("SHA-256").digest(label.getBytes(StandardCharsets.UTF_8));
            StringBuilder result = new StringBuilder("rp.app.o");  // 末段是定长的十六进制（同占位符长度），首字固定为字母：包名各段须以字母开头
            for (int i = 0; i < 8; ++i) result.append(String.format("%02x", hash[i] & 0xff));
            return result.substring(0, 23);
        } catch (Exception error) {
            throw new IOException("不能生成应用包名：" + error.getMessage());
        }
    }

    /** runner 是本机架构的 librprun.so，program 是编出的程序 .so，dataDirectory 是它的目录（其中的数据文件一并带上） */
    static byte[] build(byte[] template, File runner, File program, File dataDirectory, String abi, String label,
                        ApkSigner.SigningKey key) throws IOException {
        Map<String, byte[]> entries = new LinkedHashMap<>();
        try (ZipInputStream input = new ZipInputStream(new ByteArrayInputStream(template))) {
            for (ZipEntry entry; (entry = input.getNextEntry()) != null; ) {
                if (!entry.isDirectory()) entries.put(entry.getName(), read(input));
            }
        }
        String name = clean(label);
        byte[] manifest = entries.get("AndroidManifest.xml");
        if (manifest == null) throw new IOException("应用模板里没有清单");
        entries.put("AndroidManifest.xml", patch(manifest, name));
        entries.put("lib/" + abi + "/librprun.so", Files.bytes(runner));
        entries.put("lib/" + abi + "/librpapp.so", Files.bytes(program));
        addData(entries, dataDirectory, program, "", new long[] {0});

        ByteArrayOutputStream zip = new ByteArrayOutputStream();
        try (ZipOutputStream output = new ZipOutputStream(zip)) {
            for (Map.Entry<String, byte[]> entry : entries.entrySet()) {
                output.putNextEntry(new ZipEntry(entry.getKey()));
                output.write(entry.getValue());
                output.closeEntry();
            }
        }
        return ApkSigner.sign(zip.toByteArray(), key);
    }

    private static byte[] patch(byte[] manifest, String label) throws IOException {
        byte[] result = replace(manifest, utf16(PACKAGE_PLACEHOLDER), utf16(packageOf(label)));
        int units = LABEL_PLACEHOLDER.length();
        String text = label;
        while (text.length() > units) text = text.substring(0, text.length() - 1);
        if (!text.isEmpty() && Character.isHighSurrogate(text.charAt(text.length() - 1))) text = text.substring(0, text.length() - 1);
        while (text.length() < units) text += " ";
        return replace(result, utf16(LABEL_PLACEHOLDER), utf16(text));
    }

    private static String clean(String label) {
        StringBuilder result = new StringBuilder();
        for (int i = 0; i < label.length(); ++i) {
            char c = label.charAt(i);
            result.append(c < 0x20 ? ' ' : c);
        }
        String text = result.toString().trim();
        return text.isEmpty() ? "rp" : text;
    }

    /** 程序目录里非隐藏的文件都带进导出应用，刚编出的 .so 除外（它在 lib 里）。assets/data 首次运行时解到程序目录 */
    private static void addData(Map<String, byte[]> entries, File directory, File program, String prefix, long[] total) throws IOException {
        File[] files = directory.listFiles();
        if (files == null) return;
        Arrays.sort(files, (a, b) -> a.getName().compareTo(b.getName()));
        for (File file : files) {
            if (file.getName().startsWith(".")) continue;
            if (file.isDirectory()) {
                addData(entries, file, program, prefix + file.getName() + "/", total);
            } else if (!file.getCanonicalFile().equals(program.getCanonicalFile())) {
                total[0] += file.length();
                if (total[0] > DATA_LIMIT) throw new IOException("程序的数据文件太多，导出不了");
                entries.put("assets/data/" + prefix + file.getName(), Files.bytes(file));
            }
        }
    }

    private static byte[] read(ZipInputStream input) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        Files.copy(input, out);
        return out.toByteArray();
    }

    private static byte[] utf16(String text) {
        return text.getBytes(StandardCharsets.UTF_16LE);
    }

    /** 占位符与替换内容同长，所以每个匹配处原地替换；找不到就说明模板不是这个模板 */
    private static byte[] replace(byte[] data, byte[] from, byte[] to) throws IOException {
        if (from.length != to.length) throw new IOException("应用模板的格式不对");
        byte[] result = data.clone();
        boolean found = false;
        for (int at = 0; at + from.length <= result.length; ++at) {
            boolean same = true;
            for (int i = 0; i < from.length; ++i) {
                if (result[at + i] != from[i]) {
                    same = false;
                    break;
                }
            }
            if (same) {
                System.arraycopy(to, 0, result, at, to.length);
                found = true;
                at += from.length - 1;
            }
        }
        if (!found) throw new IOException("应用模板的格式不对");
        return result;
    }
}
