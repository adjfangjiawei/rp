package rp.ide;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.Signature;
import java.security.spec.PKCS8EncodedKeySpec;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.TimeZone;

/**
 * 在手机上为导出的应用签名：APK Signature Scheme v2，只用 Java 标准库。
 * 密钥第一次导出时生成并留存在应用里，之后导出的同名应用用同一把，可以覆盖安装。
 * 格式见 AOSP apksig 的 V2SchemeSigner 与 ApkSigningBlockUtils，Android/Tests/exportapk.py 对它独立验证。
 */
final class ApkSigner {
    static final class SigningKey {
        final byte[] certificate;
        final byte[] publicKeyInfo;
        final PrivateKey key;

        SigningKey(byte[] certificate, byte[] publicKeyInfo, PrivateKey key) {
            this.certificate = certificate;
            this.publicKeyInfo = publicKeyInfo;
            this.key = key;
        }
    }

    private static final byte[] MAGIC = "APK Sig Block 42".getBytes(StandardCharsets.US_ASCII);
    private static final int ALGORITHM_RSA_SHA256 = 0x0103;
    private static final int V2_BLOCK_ID = 0x7109871a;
    private static final int CHUNK = 1024 * 1024;

    /** file 不存在时生成并保存；内容为 u32 长度加证书、u32 长度加公钥、剩下的 PKCS8 私钥 */
    static SigningKey loadOrCreate(File file) throws IOException {
        if (file.exists()) {
            byte[] all = Files.bytes(file);
            try {
                int position = 0;
                int certificateLength = int32(all, position);
                position += 4;
                byte[] certificate = slice(all, position, certificateLength);
                position += certificateLength;
                int publicKeyLength = int32(all, position);
                position += 4;
                byte[] publicKeyInfo = slice(all, position, publicKeyLength);
                position += publicKeyLength;
                PrivateKey key = KeyFactory.getInstance("RSA")
                        .generatePrivate(new PKCS8EncodedKeySpec(slice(all, position, all.length - position)));
                return new SigningKey(certificate, publicKeyInfo, key);
            } catch (IOException error) {
                throw error;
            } catch (Exception error) {
                throw new IOException("导出签名密钥损坏：" + error.getMessage());
            }
        }
        SigningKey created = create();
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        writeInt32(out, created.certificate.length);
        out.write(created.certificate);
        writeInt32(out, created.publicKeyInfo.length);
        out.write(created.publicKeyInfo);
        out.write(created.key.getEncoded());
        try (FileOutputStream output = new FileOutputStream(file)) {
            output.write(out.toByteArray());
        }
        return created;
    }

    static SigningKey create() throws IOException {
        try {
            KeyPairGenerator generator = KeyPairGenerator.getInstance("RSA");
            generator.initialize(2048);
            KeyPair pair = generator.generateKeyPair();
            byte[] publicKeyInfo = pair.getPublic().getEncoded();
            return new SigningKey(certificate(pair.getPrivate(), publicKeyInfo), publicKeyInfo, pair.getPrivate());
        } catch (Exception error) {
            throw new IOException("不能生成导出签名密钥：" + error.getMessage());
        }
    }

    /** 给未签名的 zip 加上 v2 签名块，插入到中央目录之前，并改好 EOCD 的中央目录偏移 */
    static byte[] sign(byte[] zip, SigningKey signingKey) throws IOException {
        int eocd = eocdAt(zip);
        int cdOffset = int32(zip, eocd + 16);
        int cdSize = int32(zip, eocd + 12);
        byte[] head = slice(zip, 0, cdOffset);
        byte[] centralDir = slice(zip, cdOffset, cdSize);
        byte[] eocdBytes = slice(zip, eocd, zip.length - eocd);
        // 摘要计算时 EOCD 的中央目录偏移按签名块起始处算，不算最终 APK 里的值，见 apksig 的 copyWithModifiedCDOffset
        byte[] eocdForDigest = eocdBytes.clone();
        putInt32(eocdForDigest, 16, head.length);
        byte[] digest = contentDigest(head, centralDir, eocdForDigest);

        byte[] pairs = concat(int32(8 + digest.length), int32(ALGORITHM_RSA_SHA256), lengthPrefixed(digest));
        byte[] signedData = concat(lengthPrefixed(pairs), lengthPrefixed(lengthPrefixed(signingKey.certificate)), int32(0), int32(0));
        byte[] signature;
        try {
            Signature signer = Signature.getInstance("SHA256withRSA");
            signer.initSign(signingKey.key);
            signer.update(signedData);
            signature = signer.sign();
        } catch (Exception error) {
            throw new IOException("签名失败：" + error.getMessage());
        }
        byte[] signatures = concat(int32(8 + signature.length), int32(ALGORITHM_RSA_SHA256), lengthPrefixed(signature));
        byte[] signerBlock = concat(lengthPrefixed(signedData), lengthPrefixed(signatures), lengthPrefixed(signingKey.publicKeyInfo));
        byte[] value = lengthPrefixed(lengthPrefixed(signerBlock));
        byte[] pair = concat(int64(4 + value.length), int32(V2_BLOCK_ID), value);
        long blockSize = (long) pair.length + 8 + 8 + 16;
        byte[] block = concat(int64(blockSize - 8), pair, int64(blockSize - 8), MAGIC);
        byte[] eocdFinal = eocdBytes.clone();
        putInt32(eocdFinal, 16, head.length + block.length);
        return concat(head, block, centralDir, eocdFinal);
    }

    /** 每段各自分成 1 MB 的块，每块以 0xa5 起；总摘要以 0x5a 和块数起，接上各块摘要 */
    private static byte[] contentDigest(byte[]... segments) throws IOException {
        MessageDigest digest = sha256();
        List<byte[]> chunks = new ArrayList<>();
        for (byte[] segment : segments) {
            for (int offset = 0; offset < segment.length; ) {
                int length = Math.min(segment.length - offset, CHUNK);
                digest.reset();
                digest.update((byte) 0xa5);
                digest.update(int32(length));
                digest.update(segment, offset, length);
                chunks.add(digest.digest());
                offset += length;
            }
        }
        digest.reset();
        digest.update((byte) 0x5a);
        digest.update(int32(chunks.size()));
        for (byte[] chunk : chunks) digest.update(chunk);
        return digest.digest();
    }

    private static MessageDigest sha256() throws IOException {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (Exception error) {
            throw new IOException("没有 SHA-256：" + error.getMessage());
        }
    }

    private static int eocdAt(byte[] zip) throws IOException {
        for (int at = zip.length - 22; at >= 0 && at >= zip.length - 22 - 65536; --at) {
            if (zip[at] == 0x50 && zip[at + 1] == 0x4b && zip[at + 2] == 5 && zip[at + 3] == 6) {
                int cdOffset = int32(zip, at + 16);
                int cdSize = int32(zip, at + 12);
                if (cdOffset + cdSize == at) return at;
            }
        }
        throw new IOException("生成的 APK 格式不对");
    }

    // ---- 自签证书（DER），只需要一张能用的证书 ----

    private static byte[] certificate(PrivateKey key, byte[] publicKeyInfo) throws IOException {
        try {
            byte[] algorithm = sequence(concat(oid(unhex("2a864886f70d01010b")), new byte[] {5, 0}));
            byte[] name = sequence(set(sequence(concat(oid(unhex("550403")), utf8("rp")))));
            SimpleDateFormat format = new SimpleDateFormat("yyMMddHHmmss'Z'");
            format.setTimeZone(TimeZone.getTimeZone("UTC"));
            long now = System.currentTimeMillis();
            byte[] validity = sequence(concat(
                    utcTime(format.format(new Date(now - 86400000L))),
                    utcTime(format.format(new Date(now + 3650L * 86400000L)))));
            byte[] tbs = sequence(concat(
                    tlv((byte) 0xa0, integer(new byte[] {2})),
                    integer(new byte[] {1}),
                    algorithm, name, validity, name, publicKeyInfo));
            Signature signer = Signature.getInstance("SHA256withRSA");
            signer.initSign(key);
            signer.update(tbs);
            return sequence(concat(tbs, algorithm, bitString(signer.sign())));
        } catch (IOException error) {
            throw error;
        } catch (Exception error) {
            throw new IOException("不能生成导出签名密钥：" + error.getMessage());
        }
    }

    private static byte[] tlv(byte tag, byte[] content) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(tag);
        writeLength(out, content.length);
        out.write(content, 0, content.length);
        return out.toByteArray();
    }

    private static void writeLength(ByteArrayOutputStream out, int length) {
        if (length < 128) {
            out.write(length);
            return;
        }
        int bytes = 0;
        for (int value = length; value > 0; value >>= 8) ++bytes;
        out.write(0x80 | bytes);
        for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) out.write((length >> shift) & 0xff);
    }

    private static byte[] sequence(byte[] content) { return tlv((byte) 0x30, content); }
    private static byte[] set(byte[] content) { return tlv((byte) 0x31, content); }
    private static byte[] oid(byte[] content) { return tlv((byte) 0x06, content); }
    private static byte[] integer(byte[] content) { return tlv((byte) 0x02, content); }
    private static byte[] utf8(String text) { return tlv((byte) 0x0c, text.getBytes(StandardCharsets.UTF_8)); }
    private static byte[] utcTime(String text) { return tlv((byte) 0x17, text.getBytes(StandardCharsets.US_ASCII)); }
    private static byte[] bitString(byte[] content) { return tlv((byte) 0x03, concat(new byte[] {0}, content)); }

    private static byte[] unhex(String text) {
        byte[] result = new byte[text.length() / 2];
        for (int i = 0; i < result.length; ++i) result[i] = (byte) Integer.parseInt(text.substring(2 * i, 2 * i + 2), 16);
        return result;
    }

    // ---- 小端整数与拼接 ----

    private static byte[] int32(int value) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        writeInt32(out, value);
        return out.toByteArray();
    }

    private static byte[] int64(long value) {
        byte[] result = new byte[8];
        putInt64(result, 0, value);
        return result;
    }

    private static void writeInt32(ByteArrayOutputStream out, int value) {
        out.write(value & 0xff);
        out.write((value >> 8) & 0xff);
        out.write((value >> 16) & 0xff);
        out.write((value >> 24) & 0xff);
    }

    private static int int32(byte[] bytes, int at) throws IOException {
        if (at + 4 > bytes.length) throw new IOException("导出签名密钥损坏");
        return (bytes[at] & 0xff) | ((bytes[at + 1] & 0xff) << 8) | ((bytes[at + 2] & 0xff) << 16) | ((bytes[at + 3] & 0xff) << 24);
    }

    private static void putInt32(byte[] bytes, int at, int value) {
        bytes[at] = (byte) value;
        bytes[at + 1] = (byte) (value >> 8);
        bytes[at + 2] = (byte) (value >> 16);
        bytes[at + 3] = (byte) (value >> 24);
    }

    private static void putInt64(byte[] bytes, int at, long value) {
        for (int i = 0; i < 8; ++i) bytes[at + i] = (byte) (value >> (8 * i));
    }

    private static byte[] slice(byte[] bytes, int at, int length) throws IOException {
        if (at < 0 || length < 0 || at + length > bytes.length) throw new IOException("导出的内容不对");
        byte[] result = new byte[length];
        System.arraycopy(bytes, at, result, 0, length);
        return result;
    }

    private static byte[] lengthPrefixed(byte[] content) {
        return concat(int32(content.length), content);
    }

    private static byte[] concat(byte[]... parts) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (byte[] part : parts) out.write(part, 0, part.length);
        return out.toByteArray();
    }
}
