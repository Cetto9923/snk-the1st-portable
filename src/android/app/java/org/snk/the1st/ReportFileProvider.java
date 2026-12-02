package org.snk.the1st;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Pattern;

/** Exposes only completed diagnostic archives granted through the Android Sharesheet. */
public final class ReportFileProvider extends ContentProvider {
    static final String MIME_TYPE = "application/zip";
    private static final String AUTHORITY_SUFFIX = ".diagnostic-reports";
    private static final Pattern REPORT_NAME = Pattern.compile(
            "SNK-report-[0-9]{8}-[0-9]{6}-[0-9a-f-]{36}\\.zip");

    static File directory(Context context) throws IOException {
        return new File(context.getCacheDir().getCanonicalFile(), "diagnostic-reports");
    }

    static Uri uri(Context context, File report) {
        return new Uri.Builder().scheme("content")
                .authority(context.getPackageName() + AUTHORITY_SUFFIX)
                .appendPath(report.getName()).build();
    }

    @Override public boolean onCreate() { return true; }

    @Override public String getType(Uri uri) { return MIME_TYPE; }

    private File report(Uri uri) throws FileNotFoundException {
        Context context = getContext();
        List<String> path = uri.getPathSegments();
        if (!"content".equals(uri.getScheme()) ||
                !(context.getPackageName() + AUTHORITY_SUFFIX).equals(uri.getAuthority()) ||
                path.size() != 1 || !REPORT_NAME.matcher(path.get(0)).matches()) {
            throw new FileNotFoundException("Unknown diagnostic report");
        }
        try {
            File directory = directory(context);
            File file = new File(directory, path.get(0));
            if (file.isFile() && file.equals(file.getCanonicalFile())) return file;
        } catch (IOException ignored) { }
        throw new FileNotFoundException("Diagnostic report unavailable");
    }

    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("Diagnostic reports are read-only");
        return ParcelFileDescriptor.open(report(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection,
                                  String[] selectionArgs, String sortOrder) {
        final File file;
        try { file = report(uri); }
        catch (FileNotFoundException e) { return null; }
        String[] columns = projection == null
                ? new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE} : projection;
        List<String> supported = new ArrayList<>(columns.length);
        List<Object> values = new ArrayList<>(columns.length);
        for (String column : columns) {
            if (OpenableColumns.DISPLAY_NAME.equals(column)) values.add(file.getName());
            else if (OpenableColumns.SIZE.equals(column)) values.add(file.length());
            else continue;
            supported.add(column);
        }
        MatrixCursor result = new MatrixCursor(supported.toArray(new String[0]), 1);
        result.addRow(values);
        return result;
    }

    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }
    @Override public int delete(Uri uri, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }
}
