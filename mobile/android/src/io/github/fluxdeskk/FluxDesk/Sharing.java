package io.github.fluxdeskk.FluxDesk;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.Process;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.view.Display;
import android.view.Surface;
import java.nio.ByteBuffer;

// The screen of this phone for others, for as long as its notification shows.
// mobile/hostingandroid.cpp asks for it through Question, gives it the surface
// for the picture, and hears here how it goes. Android allows one picture for
// each answer of the owner, so there is one VirtualDisplay, which gets another
// size and another surface but stays.
public final class Sharing extends Service {
    // As in HostPhone::No and HostPhone::End.
    static final int REFUSED = 0, SILENT = 1, FAILED = 2, STOPPED = 0, SYSTEM = 1, UNSEEN = 2;
    private static final String STATE = "sharing", DOOR = "door", STOP = "stop", AGAIN = "again";
    private static final int NOTE = 1, KNOCK = 2;
    private static Sharing here;
    private static volatile boolean linked;
    // Title, button, and the names of both kinds of notification, in the language of the app.
    private static String[] words = {"FluxDesk", "Stop", "Screen sharing", "Requests"};
    private static String text = "";

    private final Handler main = new Handler(Looper.getMainLooper());
    private MediaProjection projection;
    private VirtualDisplay display;
    private PowerManager.WakeLock awake, lit;
    private WifiManager.WifiLock wifi;
    private WifiManager.MulticastLock calls;
    private Thread ears;
    private volatile boolean hearing;

    static native void began();
    static native void refused(int why);
    static native void ended(int why);
    static native void turned(int width, int height, int dpi);
    static native void controlled(boolean on);
    static native void played(boolean well);
    static native void typed();
    static native void still(int number);
    static native void heard(ByteBuffer block, int size);
    static native String edited(String text, int from, int to, boolean lines, String typed, int key, int meta);

    // The accessibility service can run without the rest of the app, and has nobody to tell then.
    public static void link(String[] texts) {
        words = texts;
        linked = true;
    }

    static boolean linked() {return linked;}

    static void no(int why) {if (linked) refused(why);}

    // Whether the person would see that the screen is shared.
    static boolean noticed(Context context) {
        final NotificationManager manager = context.getSystemService(NotificationManager.class);
        if (manager == null || !manager.areNotificationsEnabled()) return false;
        channels(manager);
        final NotificationChannel state = manager.getNotificationChannel(STATE);
        return state != null && state.getImportance() != NotificationManager.IMPORTANCE_NONE;
    }

    private static void channels(NotificationManager manager) {
        manager.createNotificationChannel(new NotificationChannel(STATE, words[2], NotificationManager.IMPORTANCE_LOW));
        manager.createNotificationChannel(new NotificationChannel(DOOR, words[3], NotificationManager.IMPORTANCE_HIGH));
    }

    public static void ask(Context context, boolean sound) {
        try {
            context.startActivity(new Intent(context, Question.class).putExtra("sound", sound).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (RuntimeException e) {
            no(FAILED);
        }
    }

    // The app ends it. Nobody has to be told.
    public static void end(final Context context) {
        new Handler(Looper.getMainLooper()).post(() -> {
            knock(context, "", "", false);
            final Sharing now = here;
            if (now != null) now.finish(-1);
        });
    }

    // What the notification says about who is here.
    public static void tell(final String what) {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (what.equals(text)) return;
            text = what;
            if (here != null) here.show();
        });
    }

    // Someone waits for an answer that only the app can give, whatever is in front.
    // Over the question itself a window with the same words would only be in the way,
    // and Android gives it every touch while it comes and goes.
    public static void knock(final Context context, final String title, final String about, final boolean seen) {
        final NotificationManager manager = context.getSystemService(NotificationManager.class);
        if (manager == null) return;
        try {
            if (title.isEmpty()) {
                manager.cancel(KNOCK);
                return;
            }
            channels(manager);
            manager.notify(KNOCK, new Notification.Builder(context, seen ? STATE : DOOR).setSmallIcon(R.drawable.ic_note).setContentTitle(title).setContentText(about)
                    .setCategory(Notification.CATEGORY_CALL).setAutoCancel(true).setTimeoutAfter(60000).setContentIntent(app(context)).build());
        } catch (RuntimeException e) {
            // The page in the app says it as well.
        }
    }

    // The picture goes to this surface from now on. False if Android gives none.
    public static synchronized boolean show(Surface surface, int width, int height) {
        final Sharing now = here;
        if (now == null || now.projection == null) return false;
        try {
            final int dpi = now.getResources().getDisplayMetrics().densityDpi;
            if (now.display == null) {
                now.display = now.projection.createVirtualDisplay("FluxDesk", width, height, dpi, DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, surface, null, now.main);
                return now.display != null;
            }
            now.display.setSurface(null);
            now.display.resize(width, height, dpi);
            now.display.setSurface(surface);
            return true;
        } catch (RuntimeException e) {
            return false;
        }
    }

    // Nobody looks. Android then draws nothing for it.
    public static synchronized void hide() {
        if (here != null && here.display != null) here.display.setSurface(null);
    }

    // Width, height and dots per inch of the whole display, as it is held now.
    public static int[] screen(Context context) {
        final DisplayMetrics all = new DisplayMetrics();
        final DisplayManager manager = context.getSystemService(DisplayManager.class);
        final Display own = manager == null ? null : manager.getDisplay(Display.DEFAULT_DISPLAY);
        if (own == null) return new int[] {0, 0, 160};
        own.getRealMetrics(all);
        return new int[] {all.widthPixels, all.heightPixels, all.densityDpi};
    }

    // The screen comes on for whoever connects, and stays on while they look.
    @SuppressWarnings("deprecation")
    public static void occupied(final boolean on) {
        new Handler(Looper.getMainLooper()).post(() -> {
            final Sharing now = here;
            if (now == null) return;
            if (now.lit != null && now.lit.isHeld()) now.lit.release();
            now.lit = null;
            final PowerManager power = now.getSystemService(PowerManager.class);
            if (!on || power == null) return;
            now.lit = power.newWakeLock(PowerManager.SCREEN_DIM_WAKE_LOCK | PowerManager.ACQUIRE_CAUSES_WAKEUP | PowerManager.ON_AFTER_RELEASE, "FluxDesk:visit");
            now.lit.acquire();
        });
    }

    // As the button at its side does.
    @SuppressWarnings("deprecation")
    static void wake(Context context) {
        try {
            context.getSystemService(PowerManager.class).newWakeLock(PowerManager.SCREEN_DIM_WAKE_LOCK | PowerManager.ACQUIRE_CAUSES_WAKEUP, "FluxDesk:wake").acquire(2000);
        } catch (RuntimeException e) {
            // It stays dark.
        }
    }

    // The sound of apps that allow it. The microphone has no part in it.
    public static synchronized boolean hear() {
        final Sharing now = here;
        if (Build.VERSION.SDK_INT < 29 || now == null || now.projection == null || now.ears != null ||
                now.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) return false;
        final AudioRecord record;
        try {
            final AudioPlaybackCaptureConfiguration which = new AudioPlaybackCaptureConfiguration.Builder(now.projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA).addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN).excludeUid(Process.myUid()).build();
            final AudioFormat format = new AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT).setSampleRate(48000)
                    .setChannelMask(AudioFormat.CHANNEL_IN_STEREO).build();
            final int least = AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_STEREO, AudioFormat.ENCODING_PCM_16BIT);
            record = new AudioRecord.Builder().setAudioFormat(format).setBufferSizeInBytes(Math.max(least, 1920 * 8))
                    .setAudioPlaybackCaptureConfig(which).build();
            record.startRecording();
        } catch (RuntimeException e) {
            return false;
        }
        now.hearing = true;
        now.ears = new Thread(() -> {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO);
            final ByteBuffer block = ByteBuffer.allocateDirect(1920); // Ten milliseconds.
            while (now.hearing) {
                final int got = record.read(block, block.capacity());
                if (got < 0) break;
                if (got > 0 && now.hearing) heard(block, got);
            }
            record.stop();
            record.release();
        }, "Phone sound");
        now.ears.start();
        return true;
    }

    public static void deaf() {
        final Thread old;
        synchronized (Sharing.class) {
            if (here == null || here.ears == null) return;
            here.hearing = false;
            old = here.ears;
            here.ears = null;
        }
        try {
            old.join(500);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    public static void open(Context context, int what) {
        final Intent intent;
        if (what == 0) intent = new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS);
        else if (what == 1) intent = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", context.getPackageName(), null));
        else intent = new Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, context.getPackageName());
        try {
            context.startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (RuntimeException e) {
            // Some makers hide that page.
        }
    }

    private static PendingIntent app(Context context) {
        final Intent open = context.getPackageManager().getLaunchIntentForPackage(context.getPackageName());
        return PendingIntent.getActivity(context, 0, open == null ? new Intent() : open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private PendingIntent self(String action) {
        return PendingIntent.getService(this, 0, new Intent(this, Sharing.class).setAction(action), PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private Notification note() {
        final Notification.Builder note = new Notification.Builder(this, STATE).setSmallIcon(R.drawable.ic_note).setContentTitle(words[0]).setContentText(text)
                .setOngoing(true).setShowWhen(false).setOnlyAlertOnce(true).setCategory(Notification.CATEGORY_SERVICE).setContentIntent(app(this))
                .setDeleteIntent(self(AGAIN)) // Android 14 lets people swipe it away. It comes back while the screen is shared.
                .addAction(new Notification.Action.Builder(null, words[1], self(STOP)).build());
        if (Build.VERSION.SDK_INT >= 31) note.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        return note.build();
    }

    private void show() {
        final NotificationManager manager = getSystemService(NotificationManager.class);
        if (manager != null) manager.notify(NOTE, note());
    }

    private final DisplayManager.DisplayListener shape = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int id) {}
        @Override public void onDisplayRemoved(int id) {}
        @Override public void onDisplayChanged(int id) {
            if (id != Display.DEFAULT_DISPLAY || !linked) return;
            final int[] now = screen(Sharing.this);
            turned(now[0], now[1], now[2]);
        }
    };

    // The notification can be turned off during the sharing too, also by someone
    // who uses this phone from elsewhere, and its button to stop goes with it.
    private final BroadcastReceiver blocked = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (projection != null && !noticed(Sharing.this)) finish(UNSEEN);
        }
    };

    private final MediaProjection.Callback end = new MediaProjection.Callback() {
        @Override public void onStop() {finish(SYSTEM);}
    };

    @Override public IBinder onBind(Intent intent) {return null;}

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        final String action = intent == null ? null : intent.getAction();
        if (STOP.equals(action)) finish(STOPPED);
        else if (AGAIN.equals(action)) {
            if (projection != null) show();
        } else if (intent != null && projection == null) begin(intent);
        if (projection == null) stopSelf();
        return START_NOT_STICKY;
    }

    private void begin(Intent intent) {
        try {
            channels(getSystemService(NotificationManager.class));
            text = "";
            if (Build.VERSION.SDK_INT >= 29) startForeground(NOTE, note(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
            else startForeground(NOTE, note());
            final Intent grant = intent.getParcelableExtra("grant");
            final MediaProjectionManager manager = getSystemService(MediaProjectionManager.class);
            projection = grant == null || manager == null ? null : manager.getMediaProjection(intent.getIntExtra("result", 0), grant);
            if (projection == null) throw new IllegalStateException("no projection");
            projection.registerCallback(end, main);
        } catch (RuntimeException e) {
            projection = null;
            stopForeground(true);
            no(FAILED);
            return;
        }
        here = this;
        keepReachable();
        getSystemService(DisplayManager.class).registerDisplayListener(shape, main);
        final IntentFilter filter = new IntentFilter(NotificationManager.ACTION_NOTIFICATION_CHANNEL_BLOCK_STATE_CHANGED);
        filter.addAction(NotificationManager.ACTION_APP_BLOCK_STATE_CHANGED);
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(blocked, filter, RECEIVER_NOT_EXPORTED);
        else registerReceiver(blocked, filter);
        final int[] now = screen(this);
        // It may have been turned off since Question looked.
        if (!linked || !noticed(this)) {
            finish(-1);
            no(SILENT);
            return;
        }
        turned(now[0], now[1], now[2]);
        began();
    }

    // Whoever may come in has to find the phone, also while its screen is off.
    private void keepReachable() {
        try {
            final PowerManager power = getSystemService(PowerManager.class);
            awake = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "FluxDesk:sharing");
            awake.acquire();
            final WifiManager manager = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            wifi = manager.createWifiLock(Build.VERSION.SDK_INT >= 34 ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY : WifiManager.WIFI_MODE_FULL_HIGH_PERF, "FluxDesk:sharing");
            wifi.acquire();
            // A code is looked for with a call to everyone on the network, which phones ignore otherwise.
            calls = manager.createMulticastLock("FluxDesk:code");
            calls.acquire();
        } catch (RuntimeException e) {
            // Sharing works without them while the screen is on.
        }
    }

    // `why` is for the app, or -1 if it knows.
    private void finish(int why) {
        final boolean was = here == this;
        if (was) Control.end();
        deaf();
        synchronized (Sharing.class) {
            if (display != null) display.release();
            display = null;
            if (was) here = null;
        }
        final MediaProjection old = projection;
        projection = null;
        if (old != null) {
            old.unregisterCallback(end);
            old.stop();
        }
        if (was) {
            getSystemService(DisplayManager.class).unregisterDisplayListener(shape);
            unregisterReceiver(blocked);
        }
        try {
            if (lit != null && lit.isHeld()) lit.release();
            if (awake != null && awake.isHeld()) awake.release();
            if (wifi != null && wifi.isHeld()) wifi.release();
            if (calls != null && calls.isHeld()) calls.release();
        } catch (RuntimeException e) {
            // Android takes them back with the service.
        }
        lit = awake = null;
        wifi = null;
        calls = null;
        stopForeground(true);
        stopSelf();
        if (was && linked && why >= 0) ended(why);
    }

    @Override public void onDestroy() {
        finish(SYSTEM);
        super.onDestroy();
    }
}
