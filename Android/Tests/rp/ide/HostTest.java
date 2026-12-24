package rp.ide;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.TimeUnit;
import javax.net.ServerSocketFactory;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

/**
 * 在电脑上测试与安卓无关的类：java rp.ide.HostTest <rpc>
 * 编译：javac -d 目录 Android/java/rp/ide/{Files,Host,Runner}.java Android/Tests/rp/ide/HostTest.java
 */
final class HostTest {
    private static int failed;

    private static void check(String name, boolean passed, Object actual) {
        if (!passed) ++failed;
        System.out.println((passed ? "通过 " : "失败 ") + name + (passed ? "" : "：" + actual));
    }

    /** 运行到结束，得到输出和返回值 */
    private static final class Run implements Runner.Listener {
        final StringBuffer output = new StringBuffer();
        final CompletableFuture<Integer> code = new CompletableFuture<>();

        @Override
        public void output(String text) {
            output.append(text);
        }

        @Override
        public void exited(int value, long milliseconds) {
            code.complete(value);
        }

        void until(String text) throws InterruptedException {
            for (int i = 0; i < 500 && output.indexOf(text) < 0; ++i) Thread.sleep(10);
        }

        String finish() throws Exception {
            code.get(40, TimeUnit.SECONDS);
            return output.toString();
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

    public static void main(String[] arguments) throws Exception {
        File directory = java.nio.file.Files.createTempDirectory("rp-host").toFile();
        Files files = new Files(new File(directory, "程序"));
        files.write("a.rp", "print 1");
        files.makeDirectory("甲/乙");
        check("读写", files.read("a.rp").equals("print 1") && files.list("").length == 2, files.list("").length);
        check("不能离开目录", errorOf(() -> files.read("../x")) != null && errorOf(() -> files.write("甲/../../x", "")) != null, "可以离开");
        check("不能删除根目录", errorOf(() -> files.delete("甲/..")) != null && files.root.exists(), "已删除");
        check("改名不覆盖", errorOf(() -> files.rename("a.rp", "甲")) != null, "已覆盖");
        String first = files.add("甲", "x/a.rp", new ByteArrayInputStream(new byte[] {(byte) 0xff}));
        String second = files.add("甲", "x/a.rp", new ByteArrayInputStream(new byte[0]));
        check("导入重名", first.equals("甲/x_a.rp") && second.equals("甲/x_a 2.rp"), first + " " + second);
        check("不是文本", String.valueOf(errorOf(() -> files.read(first))).contains("UTF-8"), null);
        files.delete("甲");
        check("删除目录", files.list("").length == 1, files.list("").length);

        List<String> opened = new CopyOnWriteArrayList<>();
        SSLContext context = localContext(directory);
        Host host = new Host(opened::add, context.getSocketFactory());
        Runner runner = new Runner(new File(arguments[0]).getAbsolutePath(), Collections.singletonMap("RP_HOST", host.address()));
        File source = files.at("a.rp");

        files.write("a.rp", "x=input(\"名字：\") print \"你好 \"+x while i:0→3{print i}");
        Run run = new Run();
        runner.run(source, run);
        run.until("名字：");
        check("输入前看到提示", run.output.toString().equals("名字："), run.output);
        check("不能同时运行", errorOf(() -> runner.run(source, run)) != null, "可以");
        runner.send("世界\n");
        check("输入输出", run.finish().equals("名字：你好 世界\n0\n1\n2\n") && run.code.get() == 0, run.output);

        files.write("a.rp", "print 1 while 1{} ");
        Run endless = new Run();
        runner.run(source, endless);
        endless.until("1");
        runner.stop();
        endless.finish();
        check("及时输出并能停止", endless.output.toString().equals("1\n") && endless.code.get() == 143, endless.output + " " + endless.code.get());
        check("停止后不能输入", errorOf(() -> runner.send("x")) != null, "可以");

        files.write("a.rp", "print 1\nprint a.b.(");
        check("检查语法", runner.check(source).startsWith("a.rp:2:"), runner.check(source));
        files.write("a.rp", "while 1{}");
        check("检查时不执行", runner.check(source).isEmpty(), runner.check(source));

        files.write("a.rp", "struct 页{↑ view r ↑{r=label(\"好\")}} w=screen(页()) show(页(),{\"stay\":0,\"title\":\"题\"})");
        Run page = new Run();
        runner.run(source, page);
        for (int i = 0; i < 500 && opened.isEmpty(); ++i) Thread.sleep(10);
        page.until("http");  // 输出隔一小段时间才送出
        runner.stop();
        page.finish();
        check("打开网页", opened.size() == 1 && page.output.toString().trim().equals(opened.get(0)), opened + " " + page.output);

        // 只对 localhost 有效的证书
        int port = serve(context.getServerSocketFactory());
        files.write("a.rp", "r=fetch(\"https://localhost:" + port + "/\") print r.status print len(r.body)");
        Run fetch = new Run();
        runner.run(source, fetch);
        check("HTTPS", fetch.finish().equals("200\n300000\n"), fetch.output);
        files.write("a.rp", "r=fetch(\"https://127.0.0.1:" + port + "/\")");
        Run wrong = new Run();
        runner.run(source, wrong);
        check("证书与主机不符时拒绝", wrong.finish().contains("No subject alternative names"), wrong.output);
        files.write("a.rp", "r=fetch(\"https://no-such-host.invalid/\")");
        Run missing = new Run();
        runner.run(source, missing);
        check("找不到主机", missing.finish().contains("找不到主机"), missing.output);
        Runner stranger = new Runner(new File(arguments[0]).getAbsolutePath(),
                Collections.singletonMap("RP_HOST", host.address().replaceFirst(":.*", ":0")));
        files.write("a.rp", "r=fetch(\"https://example.com/\")");
        Run refused = new Run();
        stranger.run(source, refused);
        check("口令不对时拒绝", refused.finish().contains("无法连接宿主应用"), refused.output);
        host.close();
        files.delete("a.rp");
        System.exit(failed == 0 ? 0 : 1);
    }
}
