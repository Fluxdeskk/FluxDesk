package io.github.fluxdeskk.FluxDesk;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionConfig;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Bundle;
import java.util.ArrayList;

// Asks the owner of the phone before each time its screen is shared, in
// windows of Android. This one has nothing to see.
public final class Question extends Activity {
    private boolean answered;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (state != null) return; // Its question is still open.
        final ArrayList<String> wanted = new ArrayList<>();
        if (Build.VERSION.SDK_INT >= 33 && missing(Manifest.permission.POST_NOTIFICATIONS)) wanted.add(Manifest.permission.POST_NOTIFICATIONS);
        if (getIntent().getBooleanExtra("sound", false) && missing(Manifest.permission.RECORD_AUDIO)) wanted.add(Manifest.permission.RECORD_AUDIO);
        if (wanted.isEmpty()) ask();
        else requestPermissions(wanted.toArray(new String[0]), 1);
    }

    private boolean missing(String permission) {return checkSelfPermission(permission) != PackageManager.PERMISSION_GRANTED;}

    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {ask();}

    private void ask() {
        // Without a notification nobody would see that the screen is shared.
        if (!Sharing.noticed(this)) {
            answer(Sharing.SILENT);
            return;
        }
        try {
            final MediaProjectionManager manager = getSystemService(MediaProjectionManager.class);
            // One app alone could not be used from elsewhere, so only the whole screen is on offer.
            final Intent question = Build.VERSION.SDK_INT >= 34 ? manager.createScreenCaptureIntent(MediaProjectionConfig.createConfigForDefaultDisplay())
                                                                : manager.createScreenCaptureIntent();
            startActivityForResult(question, 2);
        } catch (RuntimeException e) {
            answer(Sharing.FAILED);
        }
    }

    // Whoever taps the icon of the app or a link meanwhile closes the question.
    @Override protected void onDestroy() {
        if (isFinishing() && !answered) Sharing.no(Sharing.REFUSED);
        super.onDestroy();
    }

    private void answer(int why) {
        answered = true;
        Sharing.no(why);
        finish();
    }

    @Override protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (code != 2) return;
        if (result != RESULT_OK || data == null) {
            answer(Sharing.REFUSED);
            return;
        }
        try {
            startForegroundService(new Intent(this, Sharing.class).putExtra("result", result).putExtra("grant", data));
            answered = true;
            finish();
        } catch (RuntimeException e) {
            answer(Sharing.FAILED);
        }
    }
}
