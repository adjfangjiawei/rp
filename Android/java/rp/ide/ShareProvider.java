package rp.ide;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.webkit.MimeTypeMap;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;

/** 使得到授权的应用能够读取分享给它的文件 */
public final class ShareProvider extends ContentProvider {
    static Uri uriOf(Context context, File root, File file) {
        String path = file.getPath().substring(root.getPath().length());
        return new Uri.Builder().scheme("content").authority(context.getPackageName() + ".share").path(path).build();
    }

    static String typeOf(String name) {
        if (name.endsWith(".rp")) return "text/plain";
        String type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substring(name.lastIndexOf('.') + 1).toLowerCase());
        return type == null ? "application/octet-stream" : type;
    }

    private File fileOf(Uri uri) throws IOException {
        return new Files(new File(getContext().getFilesDir(), "程序")).at(uri.getPath());
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public String getType(Uri uri) {
        return typeOf(uri.getPath());
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!mode.equals("r")) throw new FileNotFoundException("只能读取");
        try {
            return ParcelFileDescriptor.open(fileOf(uri), ParcelFileDescriptor.MODE_READ_ONLY);
        } catch (IOException error) {
            throw new FileNotFoundException(error.getMessage());
        }
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] arguments, String order) {
        if (projection == null) projection = new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor result = new MatrixCursor(projection, 1);
        try {
            File file = fileOf(uri);
            Object[] row = new Object[projection.length];
            for (int i = 0; i < row.length; ++i) {
                if (projection[i].equals(OpenableColumns.DISPLAY_NAME)) row[i] = file.getName();
                else if (projection[i].equals(OpenableColumns.SIZE)) row[i] = file.length();
            }
            result.addRow(row);
        } catch (IOException error) {
            // 没有这个文件，结果为空
        }
        return result;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int delete(Uri uri, String selection, String[] arguments) {
        throw new UnsupportedOperationException();
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] arguments) {
        throw new UnsupportedOperationException();
    }
}
