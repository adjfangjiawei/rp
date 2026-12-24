package rp.ide;

import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/**
 * 替 rp 程序做它在安卓上做不到的事：用系统的 TLS 连接网站，打开网页。
 * 只在本机监听，每个连接的第一行是“口令 请求”，协议见 Source/Network.cpp 的 askHost。
 */
final class Host implements Closeable {
    interface Browser {
        void open(String url);
    }

    private static final int CONNECT_TIMEOUT = 30000;

    private final Browser browser;
    private final SSLSocketFactory factory;
    private final ServerSocket server;
    private final String token = Long.toHexString(new SecureRandom().nextLong()) + Long.toHexString(new SecureRandom().nextLong());

    Host(Browser browser, SSLSocketFactory factory) throws IOException {
        this.browser = browser;
        this.factory = factory;
        server = new ServerSocket(0, 50, InetAddress.getByName("127.0.0.1"));
        start("rp-host", this::accept);
    }

    /** 环境变量 RP_HOST 的值 */
    String address() {
        return server.getLocalPort() + ":" + token;
    }

    @Override
    public void close() throws IOException {
        server.close();
    }

    private static Thread start(String name, Runnable work) {
        Thread thread = new Thread(work, name);
        thread.setDaemon(true);
        thread.start();
        return thread;
    }

    private void accept() {
        while (!server.isClosed()) {
            try {
                Socket client = server.accept();
                start("rp-host-request", () -> serve(client));
            } catch (IOException error) {
                // 已关闭，或这个连接失败
            }
        }
    }

    private void serve(Socket client) {
        try (Socket socket = client) {
            socket.setSoTimeout(5000);
            String[] request = readLine(socket.getInputStream()).split(" ");
            socket.setSoTimeout(0);
            if (request.length < 3 || !request[0].equals(token)) return;
            if (request[1].equals("open")) {
                browser.open(request[2]);
                reply(socket, "OK");
            } else if (request[1].equals("tls") && request.length == 4) {
                tunnel(socket, request[2], Integer.parseInt(request[3]));
            }
        } catch (IOException | NumberFormatException error) {
            // 程序已断开
        }
    }

    private void tunnel(Socket client, String host, int port) throws IOException {
        try (Socket plain = new Socket()) {
            SSLSocket secure;
            try {
                plain.connect(new InetSocketAddress(host, port), CONNECT_TIMEOUT);
                plain.setTcpNoDelay(true);
                plain.setSoTimeout(CONNECT_TIMEOUT);
                secure = (SSLSocket) factory.createSocket(plain, host, port, true);
                SSLParameters parameters = secure.getSSLParameters();
                parameters.setEndpointIdentificationAlgorithm("HTTPS");  // 核对证书中的主机名
                secure.setSSLParameters(parameters);
                secure.startHandshake();
                plain.setSoTimeout(0);
            } catch (IOException | RuntimeException error) {
                reply(client, reason(error));
                return;
            }
            client.setTcpNoDelay(true);
            reply(client, "OK");
            Thread upload = start("rp-host-upload", () -> {
                pump(client, secure);
                close(secure);  // 程序已关闭连接，使另一个方向也结束
            });
            pump(secure, client);
            close(client);
            try {
                upload.join();
            } catch (InterruptedException error) {
                Thread.currentThread().interrupt();
            }
        }
    }

    private static void pump(Socket from, Socket to) {
        try {
            Files.copy(from.getInputStream(), to.getOutputStream());
        } catch (IOException error) {
            // 任何一方断开就结束
        }
    }

    private static void close(Socket socket) {
        try {
            socket.close();
        } catch (IOException error) {
            // 已断开
        }
    }

    private static String reason(Exception error) {
        String detail = String.valueOf(error.getMessage()).replaceAll("\\s+", " ");
        if (error instanceof UnknownHostException) return "找不到主机";
        if (error instanceof SocketTimeoutException) return "超时";
        if (error instanceof SSLException) return "TLS 握手失败：" + detail;
        return detail;
    }

    private static void reply(Socket socket, String line) throws IOException {
        OutputStream output = socket.getOutputStream();
        output.write((line + "\n").getBytes(StandardCharsets.UTF_8));
        output.flush();
    }

    private static String readLine(InputStream input) throws IOException {
        StringBuilder line = new StringBuilder();
        for (int c; (c = input.read()) != '\n'; line.append((char) c)) {
            if (c < 0 || line.length() > 8192) throw new IOException("请求不完整");
        }
        return line.toString();
    }
}
