package io.github.dezer04.b4s;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/**
 * Hands the log zip to the share sheet (content://<application id>.logs/<name>): "Kirim log"
 * (LogShare) packs the game's logs, device.txt and the last crash report into the cache's share/ folder,
 * and the receiving app (a chat, mail) reads it through this provider with a one-off read grant.
 */
public final class LogProvider extends ContentProvider {
    /** The manifest's ${applicationId}.logs: io.github.dezer04.b4s.logs, B4S Lite's own (two apps cannot share one). */
    static final String AUTHORITY = BuildConfig.APPLICATION_ID + ".logs";

    static File shareDir(android.content.Context context) {
        return new File(context.getCacheDir(), "share");
    }

    private File fileFor(Uri uri) throws FileNotFoundException {
        final String name = uri.getLastPathSegment();
        if (name == null || name.contains("/") || name.startsWith(".")) throw new FileNotFoundException(String.valueOf(uri));
        final File file = new File(shareDir(getContext()), name);
        if (!file.isFile()) throw new FileNotFoundException(String.valueOf(uri));
        return file;
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        return ParcelFileDescriptor.open(fileFor(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public String getType(Uri uri) {
        final String name = uri.getLastPathSegment();
        return name != null && name.endsWith(".zip") ? "application/zip" : "text/plain";
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        final MatrixCursor cursor = new MatrixCursor(new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE});
        try {
            final File file = fileFor(uri);
            cursor.addRow(new Object[] {file.getName(), file.length()});
        } catch (FileNotFoundException e) {
            // an empty cursor: nothing to share under that name
        }
        return cursor;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException("read only");
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("read only");
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("read only");
    }
}
