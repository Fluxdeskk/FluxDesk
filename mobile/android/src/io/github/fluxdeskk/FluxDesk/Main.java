package io.github.fluxdeskk.FluxDesk;

import android.content.Intent;
import android.os.Bundle;
import org.qtproject.qt.android.bindings.QtActivity;

// The window of the app. Any other app on this phone may open it, such as with
// an invitation, and Qt takes arguments for the program from what comes along.
// One of them names a folder with code to load. So the address counts here, and
// nothing else.
public class Main extends QtActivity {
    @Override
    public void onCreate(final Bundle saved) {
        strip(getIntent());
        // Out of the list of recent apps, Android starts with the last link once more.
        final Intent first = getIntent();
        if (first != null && (saved != null || (first.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) != 0))
            first.setAction(Intent.ACTION_MAIN).setData(null);
        super.onCreate(saved);
    }

    // After Android ended the app to save memory, it starts anew. In here Qt noted
    // that it runs already, so it would show its first picture and nothing else.
    @Override
    protected void onRestoreInstanceState(final Bundle saved) {
    }

    @Override
    protected void onNewIntent(final Intent intent) {
        strip(intent);
        // Android may have started the app anew for it, and then Qt does not listen yet. It looks at this once it does.
        setIntent(intent);
        super.onNewIntent(intent);
    }

    private static void strip(final Intent intent) {
        if (intent != null) intent.replaceExtras((Bundle) null);
    }
}
