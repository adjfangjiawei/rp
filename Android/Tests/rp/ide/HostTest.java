package rp.ide;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import javax.net.ServerSocketFactory;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

/**
 * 在电脑上测试与安卓无关的类：java rp.ide.HostTest <rpc-rp>
 * 编译：javac -d 目录 Android/java/rp/ide/{Compiler,Files,Host,Runner,ApkSigner,ApkBuilder}.java Android/Tests/rp/ide/HostTest.java
 */
final class HostTest {
    private static int failed;

    private static void check(String name, boolean passed, Object actual) {
        if (!passed) ++failed;
        System.out.println((passed ? "通过 " : "失败 ") + name + (passed ? "" : "：" + actual));
    }

    /** 运行到结束，得到输出和返回值 */
    private static final class Run {
        final StringBuffer output = new StringBuffer();
        final CompletableFuture<Integer> code = new CompletableFuture<>();

        void until(String text) throws InterruptedException {
            for (int i = 0; i < 500 && output.indexOf(text) < 0; ++i) Thread.sleep(10);
        }

        String finish() throws Exception {
            code.get(40, TimeUnit.SECONDS);
            return output.toString();
        }
    }

    /** 各个进程的输出，按名字分开 */
    private static final class Runs implements Runner.Listener {
        final Map<String, Run> all = new ConcurrentHashMap<>();
        private final File directory;
        private final Runner runner;

        Runs(String interpreter, String address, File directory) {
            this(interpreter, Collections.singletonMap("RP_HOST", address), directory);
        }

        Runs(String interpreter, Map<String, String> environment, File directory) {
            this.directory = directory;
            runner = new Runner(new File(interpreter).getAbsolutePath(), environment, this);
        }

        Run start(String name, String... arguments) throws IOException {
            Run run = new Run();
            all.put(name, run);
            runner.start(name, directory, Arrays.asList(arguments));
            return run;
        }

        @Override
        public void output(String name, String text) {
            all.get(name).output.append(text);
        }

        @Override
        public void exited(String name, int value, long milliseconds) {
            all.get(name).code.complete(value);
        }
    }

    interface Action {
        void run() throws IOException;
    }

    private static String errorOf(Action action) {
        try {
            action.run();
            return null;
        } catch (IOException error) {
            return error.getMessage();
        }
    }

    /** 新建一张给 localhost 的证书，并且只信任它 */
    private static SSLContext localContext(File directory) throws Exception {
        File store = new File(directory, "store.p12");
        new ProcessBuilder(System.getProperty("java.home") + "/bin/keytool", "-genkeypair", "-keystore", store.getPath(), "-storetype",
                "PKCS12", "-storepass", "secret", "-alias", "a", "-keyalg", "EC", "-dname", "CN=localhost", "-ext", "san=dns:localhost")
                .inheritIO().start().waitFor();
        char[] password = "secret".toCharArray();
        KeyStore keys = KeyStore.getInstance("PKCS12");
        try (FileInputStream input = new FileInputStream(store)) {
            keys.load(input, password);
        }
        KeyStore trusted = KeyStore.getInstance("PKCS12");
        trusted.load(null, null);
        trusted.setCertificateEntry("a", keys.getCertificate("a"));
        KeyManagerFactory own = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        own.init(keys, password);
        TrustManagerFactory trust = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        trust.init(trusted);
        SSLContext context = SSLContext.getInstance("TLS");
        context.init(own.getKeyManagers(), trust.getTrustManagers(), null);
        return context;
    }

    /** 对每个请求回答 300000 个字节，返回端口 */
    private static int serve(ServerSocketFactory factory) throws IOException {
        ServerSocket server = factory.createServerSocket(0);
        Thread thread = new Thread(() -> {
            while (true) {
                try (Socket client = server.accept()) {
                    StringBuilder request = new StringBuilder();
                    while (request.indexOf("\r\n\r\n") < 0) {
                        int c = client.getInputStream().read();
                        if (c < 0) throw new IOException("请求不完整");
                        request.append((char) c);
                    }
                    client.getOutputStream().write("HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n".getBytes(StandardCharsets.UTF_8));
                    client.getOutputStream().write(new byte[300000]);
                } catch (IOException error) {
                    // 握手被拒绝，等下一个
                }
            }
        });
        thread.setDaemon(true);
        thread.start();
        return server.getLocalPort();
    }

    private static byte[] archive(String... namesAndContents) throws IOException {
        ByteArrayOutputStream result = new ByteArrayOutputStream();
        try (ZipOutputStream output = new ZipOutputStream(result)) {
            for (int i = 0; i < namesAndContents.length; i += 2) {
                output.putNextEntry(new ZipEntry(namesAndContents[i]));
                output.write(namesAndContents[i + 1].getBytes(StandardCharsets.UTF_8));
            }
        }
        return result.toByteArray();
    }

    /** 用转而执行系统中 c++ 的脚本代替手机上的 g++ */
    private static void testCompiler(String interpreter, File directory, Files files) throws Exception {
        File programs = new File(directory, "programs");
        programs.mkdirs();
        File program = new File(programs, "libgxx.so");
        java.nio.file.Files.write(program.toPath(), "#!/bin/sh\nexec c++ \"$@\"\n".getBytes(StandardCharsets.UTF_8));
        program.setExecutable(true);
        File place = new File(directory, "gcc");
        Compiler compiler = new Compiler(place, programs);
        Compiler.Linker linker = (target, path) -> java.nio.file.Files.createSymbolicLink(new File(path).toPath(), new File(target).toPath());
        Map<String, String> environment = new HashMap<>();
        environment.put("XDG_CACHE_HOME", new File(directory, "cache").getPath());
        compiler.describe(environment);
        files.write("a.rp", "x=extern \"cpp\"{int f(int a){return a*2;} exportrp f;} print x(21)");
        Run run = new Runs(interpreter, environment, files.root).start("甲", "--live", "a.rp");
        Thread.sleep(500);
        byte[] first = archive("链接.txt", "bin/g++ libgxx.so\n", "include/a.h", "1", "旧", "");
        compiler.unpack(() -> new ByteArrayInputStream(first), "1", linker);
        check("等到编译器解压完", run.finish().equals("42\n"), run.output);
        compiler.unpack(() -> { throw new IOException("不应再次解压"); }, "1", linker);
        byte[] second = archive("链接.txt", "bin/g++ libgxx.so\n", "include/a.h", "2");
        compiler.unpack(() -> new ByteArrayInputStream(second), "2", linker);
        String header = new String(Files.bytes(new File(place, "include/a.h")), StandardCharsets.UTF_8);
        check("更新编译器", header.equals("2") && !new File(place, "旧").exists() && program.exists() && !new File(directory, "gcc.old").exists(), header);
    }

    /** 导出 APK：在电脑上真编译一个带 extern "cpp" 的程序，打包后检查条目、清单替换，并按 v2 方案独立验签 */
    private static void testExport(String interpreter, File directory, Files files) throws Exception {
        files.write("导出程序.rp", "x=extern \"cpp\"{int f(int a){return a*2;} exportrp f;} print x(21)");
        files.write("数据.txt", "数据内容");
        ProcessBuilder compile = new ProcessBuilder(new File(interpreter).getAbsolutePath(), "导出程序.rp", "-o", "导出程序.so").directory(files.root);  // 相对路径会在子进程目录中找，找不到
        compile.environment().put("RP_CXX", "c++");
        Process process = compile.redirectErrorStream(true).start();
        String log = new String(process.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        check("编译出程序", process.waitFor() == 0, log);
        File program = files.at("导出程序.so");

        ByteArrayOutputStream templateBuffer = new ByteArrayOutputStream();
        try (ZipOutputStream template = new ZipOutputStream(templateBuffer)) {
            template.putNextEntry(new ZipEntry("AndroidManifest.xml"));
            template.write(("头" + ApkBuilder.PACKAGE_PLACEHOLDER + "中" + ApkBuilder.LABEL_PLACEHOLDER + "尾")
                    .getBytes(StandardCharsets.UTF_16LE));
            template.putNextEntry(new ZipEntry("classes.dex"));
            template.write(new byte[] {1, 2, 3});
            template.putNextEntry(new ZipEntry("resources.arsc"));
            template.write(new byte[] {4});
        }
        File runner = new File(directory, "librprun.so");
        java.nio.file.Files.write(runner.toPath(), new byte[] {9, 8, 7});
        File keyFile = new File(directory, "导出签名.key");
        ApkSigner.SigningKey key = ApkSigner.loadOrCreate(keyFile);
        check("签名密钥留存", Arrays.equals(ApkSigner.loadOrCreate(keyFile).certificate, key.certificate), "每次导出密钥都不同");
        byte[] apk = ApkBuilder.build(templateBuffer.toByteArray(), runner, program, files.root, "x86_64", "我的应用", key);
        check("同名应用包名不变", ApkBuilder.packageOf("我的应用").equals(ApkBuilder.packageOf("我的应用")), "包名不稳定");

        Map<String, byte[]> entries = new java.util.LinkedHashMap<>();
        try (java.util.zip.ZipInputStream input = new java.util.zip.ZipInputStream(new ByteArrayInputStream(apk))) {
            for (ZipEntry entry; (entry = input.getNextEntry()) != null; ) {
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                Files.copy(input, out);
                entries.put(entry.getName(), out.toByteArray());
            }
        }
        String manifest = new String(entries.get("AndroidManifest.xml"), StandardCharsets.UTF_16LE);
        check("导出条目", entries.containsKey("lib/x86_64/librprun.so") && entries.containsKey("lib/x86_64/librpapp.so")
                && Arrays.equals(entries.get("lib/x86_64/librpapp.so"), Files.bytes(program))
                && "数据内容".equals(new String(entries.get("assets/data/数据.txt"), StandardCharsets.UTF_8))
                && !entries.containsKey("assets/data/导出程序.so"), entries.keySet());
        check("清单已替换", manifest.contains(ApkBuilder.packageOf("我的应用")) && manifest.contains("我的应用"), manifest);
        check("v2 签名", verifyV2(apk), "签名验证失败");
    }

    /** 按 APK Signature Scheme v2 独立验证：块魔数、摘要链和 RSA 签名 */
    private static boolean verifyV2(byte[] apk) throws Exception {
        int eocd = -1;
        for (int at = apk.length - 22; at >= 0; --at) {
            if (apk[at] == 0x50 && apk[at + 1] == 0x4b && apk[at + 2] == 5 && apk[at + 3] == 6) { eocd = at; break; }
        }
        if (eocd < 0) return false;
        int cdAt = ApkSignerInt.le32(apk, eocd + 16);
        if (!"APK Sig Block 42".equals(new String(apk, cdAt - 16, 16, StandardCharsets.US_ASCII))) return false;
        int blockStart = (int) (cdAt - ApkSignerInt.le64(apk, cdAt - 24) - 8);
        byte[] value = null;
        for (int at = blockStart + 8; at < cdAt - 24; ) {
            long size = ApkSignerInt.le64(apk, at);
            if (ApkSignerInt.le32(apk, at + 8) == 0x7109871a) value = Arrays.copyOfRange(apk, at + 12, (int) (at + 8 + size));
            at += 8 + (int) size;
        }
        if (value == null) return false;
        byte[] signer = ApkSignerInt.field(ApkSignerInt.field(value, 0), 0);
        byte[] signedData = ApkSignerInt.field(signer, 0);
        byte[] signatures = ApkSignerInt.field(signer, 1);
        byte[] publicKey = ApkSignerInt.field(signer, 2);
        // 摘要对与签名对的开头都是 u32(总长) + u32(算法)，后面是长度前缀的内容
        byte[] digestPairs = ApkSignerInt.field(signedData, 0);
        int digestLength = ApkSignerInt.le32(digestPairs, 8);
        if (ApkSignerInt.le32(digestPairs, 4) != 0x0103) return false;
        byte[] expected = Arrays.copyOfRange(digestPairs, 12, 12 + digestLength);
        int signatureLength = ApkSignerInt.le32(signatures, 8);
        if (ApkSignerInt.le32(signatures, 4) != 0x0103) return false;
        byte[] signature = Arrays.copyOfRange(signatures, 12, 12 + signatureLength);
        byte[] head = Arrays.copyOfRange(apk, 0, blockStart);
        byte[] centralDir = Arrays.copyOfRange(apk, cdAt, eocd);
        byte[] eocdForDigest = Arrays.copyOfRange(apk, eocd, apk.length);
        ApkSignerInt.put32(eocdForDigest, 16, blockStart);
        java.security.MessageDigest digest = java.security.MessageDigest.getInstance("SHA-256");
        java.util.List<byte[]> chunks = new java.util.ArrayList<>();
        for (byte[] segment : new byte[][] {head, centralDir, eocdForDigest}) {
            for (int offset = 0; offset < segment.length; ) {
                int length = Math.min(segment.length - offset, 1024 * 1024);
                digest.reset();
                digest.update((byte) 0xa5);
                digest.update(ApkSignerInt.bytes32(length));
                digest.update(segment, offset, length);
                chunks.add(digest.digest());
                offset += length;
            }
        }
        digest.reset();
        digest.update((byte) 0x5a);
        digest.update(ApkSignerInt.bytes32(chunks.size()));
        for (byte[] chunk : chunks) digest.update(chunk);
        if (!Arrays.equals(expected, digest.digest())) return false;
        java.security.Signature verifier = java.security.Signature.getInstance("SHA256withRSA");
        verifier.initVerify(java.security.KeyFactory.getInstance("RSA")
                .generatePublic(new java.security.spec.X509EncodedKeySpec(publicKey)));
        verifier.update(signedData);
        return verifier.verify(signature);
    }

    /** 测试里读签名块用的小端工具 */
    private static final class ApkSignerInt {
        static int le32(byte[] bytes, int at) {
            return (bytes[at] & 0xff) | ((bytes[at + 1] & 0xff) << 8) | ((bytes[at + 2] & 0xff) << 16) | ((bytes[at + 3] & 0xff) << 24);
        }

        static long le64(byte[] bytes, int at) {
            long result = 0;
            for (int i = 7; i >= 0; --i) result = (result << 8) | (bytes[at + i] & 0xffL);
            return result;
        }

        static void put32(byte[] bytes, int at, int value) {
            bytes[at] = (byte) value;
            bytes[at + 1] = (byte) (value >> 8);
            bytes[at + 2] = (byte) (value >> 16);
            bytes[at + 3] = (byte) (value >> 24);
        }

        static byte[] bytes32(int value) {
            byte[] result = new byte[4];
            put32(result, 0, value);
            return result;
        }

        /** 取第 index 个长度前缀字段的内容 */
        static byte[] field(byte[] bytes, int skipping) {
            int at = 0;
            byte[] result = null;
            for (int i = 0; i <= skipping; ++i) {
                int length = le32(bytes, at);
                result = Arrays.copyOfRange(bytes, at + 4, at + 4 + length);
                at += 4 + length;
            }
            return result;
        }
    }

    public static void main(String[] arguments) throws Exception {
        File directory = java.nio.file.Files.createTempDirectory("rp-host").toFile();
        Files files = new Files(new File(directory, "程序"));
        files.write("a.rp", "print 1");
        check("写入", new String(Files.bytes(files.at("a.rp")), StandardCharsets.UTF_8).equals("print 1") && files.root.list().length == 1, files.root.list().length);
        check("不能离开目录", errorOf(() -> files.at("../x")) != null && errorOf(() -> files.write("甲/../../x", "")) != null, "可以离开");
        String first = files.add("", "x/a.rp", new ByteArrayInputStream(new byte[] {(byte) 0xff}));
        String second = files.add("", "x/a.rp", new ByteArrayInputStream(new byte[0]));
        check("导入重名", first.equals("x_a.rp") && second.equals("x_a 2.rp"), first + " " + second);

        List<String> opened = new CopyOnWriteArrayList<>();
        SSLContext context = localContext(directory);
        Host host = new Host(opened::add, context.getSocketFactory());
        Runs runs = new Runs(arguments[0], host.address(), files.root);
        Runner runner = runs.runner;

        files.write("a.rp", "x=input(\"名字：\") print \"你好 \"+x while i:0→3{print i}");
        Run run = runs.start("甲", "--live", "a.rp");
        run.until("名字：");
        check("输入前看到提示", run.output.toString().equals("名字："), run.output);
        check("名字不能重复", errorOf(() -> runner.start("甲", files.root, Arrays.asList("a.rp"))) != null, "可以");
        Run other = runs.start("乙", "--live", "a.rp");
        other.until("名字：");
        runner.send("甲", "世界\n");
        check("输入输出", run.finish().equals("名字：你好 世界\n0\n1\n2\n") && run.code.get() == 0, run.output);
        check("同时运行的互不影响", other.output.toString().equals("名字："), other.output);
        runner.end("乙");
        check("输入结束", other.finish().contains("你好"), other.output);

        // 程序不读输入时也立即返回，之后仍能送到
        files.write("a.rp", "t=time() while time()-t<1{} print len(input())");
        Run busy = runs.start("忙", "--live", "a.rp");
        StringBuilder large = new StringBuilder();
        for (int i = 0; i < 300000; ++i) large.append('x');
        long before = System.nanoTime();
        runner.send("忙", large + "\n");
        check("输入不必等待", System.nanoTime() - before < 500000000L, (System.nanoTime() - before) / 1000000);
        check("较长的输入", busy.finish().equals("300000\n"), busy.output);

        files.write("a.rp", "print 1 while 1{} ");
        Run endless = runs.start("甲", "--live", "a.rp");
        endless.until("1");
        runner.stop("甲");
        endless.finish();
        check("及时输出并能停止", endless.output.toString().equals("1\n") && endless.code.get() == 143, endless.output + " " + endless.code.get());
        check("停止后不能输入", errorOf(() -> runner.send("甲", "x")) != null, "可以");

        files.write("a.rp", "struct 页{↑ view r ↑{r=label(\"好\")}} w=screen(页()) show(页(),{\"stay\":0,\"title\":\"题\"})");
        Run page = runs.start("甲", "--live", "a.rp");
        for (int i = 0; i < 500 && opened.isEmpty(); ++i) Thread.sleep(10);
        page.until("http");  // 输出隔一小段时间才送出
        runner.stop("甲");
        page.finish();
        check("打开网页", opened.size() == 1 && page.output.toString().trim().equals(opened.get(0)), opened + " " + page.output);

        // 只对 localhost 有效的证书
        int port = serve(context.getServerSocketFactory());
        files.write("a.rp", "r=fetch(\"https://localhost:" + port + "/\") print r.status print len(r.body)");
        Run fetch = runs.start("甲", "--live", "a.rp");
        check("HTTPS", fetch.finish().equals("200\n300000\n"), fetch.output);
        files.write("a.rp", "r=fetch(\"https://127.0.0.1:" + port + "/\")");
        Run wrong = runs.start("甲", "--live", "a.rp");
        check("证书与主机不符时拒绝", wrong.finish().contains("No subject alternative names"), wrong.output);
        files.write("a.rp", "r=fetch(\"https://no-such-host.invalid/\")");
        Run missing = runs.start("甲", "--live", "a.rp");
        check("找不到主机", missing.finish().contains("找不到主机"), missing.output);
        Runs strangers = new Runs(arguments[0], host.address().replaceFirst(":.*", ":0"), files.root);
        files.write("a.rp", "r=fetch(\"https://example.com/\")");
        Run refused = strangers.start("甲", "--live", "a.rp");
        check("口令不对时拒绝", refused.finish().contains("无法连接宿主应用"), refused.output);
        testCompiler(arguments[0], directory, files);
        testExport(arguments[0], directory, files);
        host.close();
        System.exit(failed == 0 ? 0 : 1);
    }
}
