package rp.ide;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/** 程序目录中的文件。路径都相对于根目录，用 / 分隔，不能离开根目录。其余操作由编辑器自己（ide/编辑器.rp）完成。 */
final class Files {
    final File root;

    Files(File root) throws IOException {
        root.mkdirs();
        this.root = root.getCanonicalFile();
    }

    File at(String path) throws IOException {
        File file = new File(root, path).getCanonicalFile();
        if (!file.equals(root) && !file.getPath().startsWith(root.getPath() + File.separator)) {
            throw new IOException("路径不在程序目录中：" + path);
        }
        return file;
    }

    /** 除根目录本身以外的文件，用于会改动它的操作 */
    private File item(String path) throws IOException {
        File file = at(path);
        if (file.equals(root)) throw new IOException("名字不能为空");
        return file;
    }

    static byte[] bytes(File file) throws IOException {
        ByteArrayOutputStream result = new ByteArrayOutputStream();
        try (InputStream input = new FileInputStream(file)) {
            copy(input, result);
        }
        return result.toByteArray();
    }

    /** 先写到临时文件再替换，中途出错时保留原来的内容 */
    void write(String path, String text) throws IOException {
        File file = item(path);
        File partial = new File(file.getParentFile(), "." + file.getName() + ".tmp");
        try (OutputStream output = new FileOutputStream(partial)) {
            output.write(text.getBytes(StandardCharsets.UTF_8));
        }
        if (!partial.renameTo(file)) {
            partial.delete();
            throw new IOException("无法写入“" + path + "”");
        }
    }

    /** 从外部导入，重名时在名字后加编号。返回新的路径 */
    String add(String directory, String name, InputStream input) throws IOException {
        name = name.replace('/', '_').replace('\\', '_');
        int dot = name.lastIndexOf('.');
        String stem = dot > 0 ? name.substring(0, dot) : name;
        String extension = dot > 0 ? name.substring(dot) : "";
        String prefix = directory.isEmpty() ? "" : directory + "/";
        String path = prefix + name;
        for (int i = 2; item(path).exists(); ++i) path = prefix + stem + " " + i + extension;
        try (OutputStream output = new FileOutputStream(item(path))) {
            copy(input, output);
        }
        return path;
    }

    static void copy(InputStream input, OutputStream output) throws IOException {
        byte[] buffer = new byte[65536];
        for (int count; (count = input.read(buffer)) > 0; ) output.write(buffer, 0, count);
    }
}
