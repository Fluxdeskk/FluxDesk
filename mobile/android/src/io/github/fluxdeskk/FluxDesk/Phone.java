package io.github.fluxdeskk.FluxDesk;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Environment;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.view.HapticFeedbackConstants;
import android.view.Window;
import android.view.WindowManager;
import android.webkit.MimeTypeMap;
import androidx.core.content.FileProvider;
import androidx.core.view.WindowCompat;
import androidx.core.view.WindowInsetsControllerCompat;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Locale;

// What the viewer needs from Android and Qt has no call for. mobile/androidphone.cpp
// calls these. None of them throws, and those that touch the window go to its thread.
public final class Phone {
    private static WifiManager.WifiLock wifi;
    private static long clipSeen;

    private Phone() {}

    // During a session the screen stays on, and Wi-Fi does not save power
    // between packets, which would delay each of them.
    public static void session(final Context context, final boolean on, final boolean lit) {
        if (context instanceof Activity) {
            final Activity activity = (Activity) context;
            activity.runOnUiThread(() -> {
                if (lit) activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                else activity.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            });
        }
        try {
            if (wifi == null) {
                final WifiManager manager = (WifiManager) context.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
                if (manager == null) return;
                wifi = manager.createWifiLock(Build.VERSION.SDK_INT >= 29 ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                                                                          : WifiManager.WIFI_MODE_FULL_HIGH_PERF, "FluxDesk:session");
                wifi.setReferenceCounted(false);
            }
            if (on) wifi.acquire();
            else if (wifi.isHeld()) wifi.release();
        } catch (RuntimeException e) {
            wifi = null; // The session works without it.
        }
    }

    // The name its owner gave this device, or its model.
    public static String name(Context context) {
        String name = null;
        try {
            name = Settings.Global.getString(context.getContentResolver(), Settings.Global.DEVICE_NAME);
        } catch (RuntimeException e) {
            // Some makers do not let apps read it.
        }
        if (name != null && !name.trim().isEmpty()) return name.trim();
        final String maker = Build.MANUFACTURER == null ? "" : Build.MANUFACTURER, model = Build.MODEL == null ? "" : Build.MODEL;
        if (model.isEmpty()) return "Android";
        if (maker.isEmpty() || model.toLowerCase(Locale.ROOT).startsWith(maker.toLowerCase(Locale.ROOT))) return model;
        return maker.substring(0, 1).toUpperCase(Locale.ROOT) + maker.substring(1) + " " + model;
    }

    public static void toBackground(final Context context) {
        if (context instanceof Activity) ((Activity) context).runOnUiThread(() -> ((Activity) context).moveTaskToBack(true));
    }

    // The bars of the system take the color of the app. Their symbols are dark
    // on a light one.
    public static void bars(final Context context, final boolean dark, final int color) {
        if (!(context instanceof Activity)) return;
        final Activity activity = (Activity) context;
        activity.runOnUiThread(() -> {
            try {
                final Window window = activity.getWindow();
                window.addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS);
                window.setStatusBarColor(color);
                window.setNavigationBarColor(color);
                final WindowInsetsControllerCompat look = WindowCompat.getInsetsController(window, window.getDecorView());
                look.setAppearanceLightStatusBars(!dark);
                look.setAppearanceLightNavigationBars(!dark);
            } catch (RuntimeException e) {
                // They keep the colors of the phone.
            }
        });
    }

    public static void buzz(final Context context) {
        if (!(context instanceof Activity)) return;
        final Activity activity = (Activity) context;
        activity.runOnUiThread(() -> activity.getWindow().getDecorView().performHapticFeedback(HapticFeedbackConstants.LONG_PRESS));
    }

    // When something was last copied. The description alone does not make
    // Android say that the app read the clipboard. In the background Android
    // tells nothing, so the last answer stays.
    public static synchronized long copied(Context context) {
        try {
            final ClipboardManager manager = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
            final ClipDescription about = manager == null ? null : manager.getPrimaryClipDescription();
            if (about != null) clipSeen = about.getTimestamp();
        } catch (RuntimeException e) {
            // As if nothing had changed.
        }
        return clipSeen;
    }

    // Whether an app such as a password manager marked what it copied.
    public static boolean secret(Context context) {
        try {
            final ClipboardManager manager = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
            final ClipDescription about = manager == null ? null : manager.getPrimaryClipDescription();
            return about != null && about.getExtras() != null && about.getExtras().getBoolean("android.content.extra.IS_SENSITIVE", false);
        } catch (RuntimeException e) {
            return false;
        }
    }

    // A picture of ours in the clipboard. The file has to be in our own files.
    public static boolean copyImage(Context context, String path) {
        try {
            final Uri uri = FileProvider.getUriForFile(context, context.getPackageName() + ".qtprovider", new File(path));
            final ClipboardManager manager = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
            if (manager == null) return false;
            manager.setPrimaryClip(ClipData.newUri(context.getContentResolver(), "FluxDesk", uri));
            return true;
        } catch (RuntimeException e) {
            return false;
        }
    }

    // The name of a document that another app offers.
    public static String documentName(Context context, String address) {
        try (Cursor cursor = context.getContentResolver().query(Uri.parse(address), new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst() && !cursor.isNull(0)) return cursor.getString(0);
        } catch (RuntimeException e) {
            // Its address has to do.
        }
        final String last = Uri.parse(address).getLastPathSegment();
        return last == null ? "" : last;
    }

    // Copies a document into a file of ours. Returns its size, or -1.
    public static long fetch(Context context, String address, String path, long limit) {
        try (InputStream in = context.getContentResolver().openInputStream(Uri.parse(address)); OutputStream out = new FileOutputStream(path)) {
            return in == null ? -1 : pour(in, out, limit);
        } catch (IOException | RuntimeException e) {
            return -1;
        }
    }

    // Moves a received file to Downloads/FluxDesk, where every app finds it.
    // Android gives it another name rather than replace a file. Returns the
    // place, or an empty text.
    public static String keep(Context context, String path, String folder, String name) {
        final File file = new File(path);
        if (Build.VERSION.SDK_INT < 29) return keepOld(context, file, folder, name);
        final ContentResolver resolver = context.getContentResolver();
        Uri uri = null;
        try {
            final ContentValues values = new ContentValues();
            values.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            final int dot = name.lastIndexOf('.');
            final String type = dot < 0 ? null : MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substring(dot + 1).toLowerCase(Locale.ROOT));
            values.put(MediaStore.MediaColumns.MIME_TYPE, type == null ? "application/octet-stream" : type);
            values.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/" + folder);
            values.put(MediaStore.MediaColumns.IS_PENDING, 1);
            uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
            if (uri == null) return "";
            try (InputStream in = new FileInputStream(file); OutputStream out = resolver.openOutputStream(uri)) {
                if (out == null || pour(in, out, Long.MAX_VALUE) != file.length()) throw new IOException("incomplete");
            }
            values.clear();
            values.put(MediaStore.MediaColumns.IS_PENDING, 0);
            resolver.update(uri, values, null, null);
            file.delete();
            return "Downloads/" + folder;
        } catch (IOException | RuntimeException e) {
            try {
                if (uri != null) resolver.delete(uri, null, null);
            } catch (RuntimeException ignored) {
                // Android removes unfinished files after a while.
            }
            return "";
        }
    }

    // Android 9 has no such way without access to all files, so the file goes
    // to the app's own folder on the shared storage.
    private static String keepOld(Context context, File file, String folder, String name) {
        final File base = context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS);
        if (base == null) return "";
        final File target = new File(base, folder);
        if (!target.isDirectory() && !target.mkdirs()) return "";
        final int dot = name.lastIndexOf('.');
        final String stem = dot > 0 ? name.substring(0, dot) : name, end = dot > 0 ? name.substring(dot) : "";
        File next = new File(target, name);
        for (int i = 2; next.exists() && i < 1000; ++i) next = new File(target, stem + " (" + i + ")" + end);
        if (next.exists()) return "";
        try (InputStream in = new FileInputStream(file); OutputStream out = new FileOutputStream(next)) {
            if (pour(in, out, Long.MAX_VALUE) != file.length()) throw new IOException("incomplete");
        } catch (IOException e) {
            next.delete();
            return "";
        }
        file.delete();
        return target.getPath();
    }

    private static long pour(InputStream in, OutputStream out, long limit) throws IOException {
        final byte[] block = new byte[256 * 1024];
        long total = 0;
        for (int got; (got = in.read(block)) >= 0; ) {
            total += got;
            if (total > limit) return -1;
            out.write(block, 0, got);
        }
        return total;
    }
}
