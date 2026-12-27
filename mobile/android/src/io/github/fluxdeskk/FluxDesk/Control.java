package io.github.fluxdeskk.FluxDesk;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.accessibilityservice.GestureDescription;
import android.accessibilityservice.InputMethod;
import android.content.Intent;
import android.graphics.Path;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.inputmethod.EditorInfo;
import java.util.ArrayDeque;
import java.util.function.Consumer;

// The finger and the keys of someone who was let in, see mobile/hosting.h. The
// owner of the phone turns this on in Android's settings. It does nothing by
// itself, listens to no events, and looks only at the text field with the
// focus, and only to type there. Every call comes from a session with control.
// The app asks for one thing at a time, and played() or typed() answers it.
public final class Control extends AccessibilityService {
    private static volatile Control here;
    // The number of the last halt(), or 0 while nothing is shared. What was
    // asked for under another number no longer happens.
    private static volatile int round;
    private final Handler main = new Handler(Looper.getMainLooper());
    private GestureDescription.StrokeDescription last;
    private int turn;    // The number of what happens right now.
    private int moving;  // Gestures that Android has not ended yet.
    private int halting; // The halt() that waits for that.
    // The field that was typed into last, and what it holds since then. Browsers
    // tell of a change only later, and of a password only dots. Before Android 13.
    private AccessibilityNodeInfo typing, mineIn;
    private String mine = "";
    private int mineFrom, mineTo;
    private long mineAt;

    public static boolean on() {return here != null;}

    @Override protected void onServiceConnected() {
        if (Build.VERSION.SDK_INT >= 33) {
            // The text field then takes keys as from a keyboard.
            final AccessibilityServiceInfo info = getServiceInfo();
            info.flags |= AccessibilityServiceInfo.FLAG_INPUT_METHOD_EDITOR;
            setServiceInfo(info);
        }
        here = this;
        if (Sharing.linked()) Sharing.controlled(true);
    }

    @Override public boolean onUnbind(Intent intent) {
        gone();
        return super.onUnbind(intent);
    }

    @Override public void onDestroy() {
        gone();
        super.onDestroy();
    }

    private void gone() {
        if (here != this) return;
        here = null;
        mine = "";
        typing = mineIn = null;
        // Android ends the gestures of a service that is gone, and tells nobody.
        last = null;
        moving = 0;
        still();
        if (Sharing.linked()) Sharing.controlled(false);
    }

    @Override public void onAccessibilityEvent(AccessibilityEvent event) {}
    @Override public void onInterrupt() {}

    // While the screen is off, the first thing that someone does turns it on, and
    // does nothing else.
    private boolean woke() {
        final PowerManager power = getSystemService(PowerManager.class);
        if (power == null || power.isInteractive()) return false;
        Sharing.wake(this);
        return true;
    }

    private static Path path(float[] points) {
        final Path path = new Path();
        path.moveTo(points[0], points[1]);
        if (points.length == 2) path.lineTo(points[0], points[1]);
        for (int i = 2; i + 1 < points.length; i += 2) path.lineTo(points[i], points[i + 1]);
        return path;
    }

    private boolean over(int mine) {return mine == 0 || mine != round || here != this;}

    // Nothing of what was asked for until now happens any more, and a finger
    // that is down goes. Sharing.still() answers with this number after that.
    public static void halt(final int number) {
        round = number;
        final Control now = here;
        if (now == null) Sharing.still(number);
        else now.main.post(() -> now.rest(number));
    }

    // The sharing is over.
    static void end() {
        round = 0;
        final Control now = here;
        if (now != null) now.rest(0);
    }

    private void rest(int number) {
        halting = number;
        if (here == this && (moving > 0 || last != null)) lift();
        if (moving == 0) still();
    }

    // Android ends a stroke when the next one does not go on where it was. This
    // one goes on from a stroke that never was, so all it does is that.
    private void lift() {
        last = null;
        boolean sent = false;
        try {
            final Path spot = path(new float[] {0, 0});
            final GestureDescription.StrokeDescription never = new GestureDescription.StrokeDescription(spot, 0, 1, true);
            sent = dispatchGesture(new GestureDescription.Builder().addStroke(never.continueStroke(spot, 0, 1, false)).build(), new GestureResultCallback() {
                @Override public void onCompleted(GestureDescription gesture) {ended();}
                @Override public void onCancelled(GestureDescription gesture) {ended();}
            }, main);
        } catch (RuntimeException e) {
            // The service goes away right now, and its gestures with it.
        }
        if (sent) ++moving;
    }

    private void ended() {
        moving = Math.max(0, moving - 1);
        if (moving == 0) still();
    }

    private void still() {
        final int number = halting;
        halting = 0;
        if (number != 0) Sharing.still(number);
    }

    // One piece of a stroke. The next one comes after played().
    public static void play(final float[] points, final float[] other, final int ms, final boolean begins, final boolean goesOn) {
        final Control now = here;
        final int mine = round;
        if (now == null) {
            Sharing.played(false);
            return;
        }
        now.main.post(() -> {
            if (now.over(mine)) Sharing.played(false);
            else now.stroke(points, other, ms, begins, goesOn);
        });
    }

    private void stroke(float[] points, float[] other, int ms, boolean begins, boolean goesOn) {
        boolean sent = false;
        if (begins && woke()) {
            Sharing.played(false);
            return;
        }
        try {
            final GestureDescription.Builder all = new GestureDescription.Builder();
            if (!begins && last == null) throw new IllegalStateException("no finger");
            last = begins ? new GestureDescription.StrokeDescription(path(points), 0, ms, goesOn) : last.continueStroke(path(points), 0, ms, goesOn);
            all.addStroke(last);
            if (other.length >= 2) all.addStroke(new GestureDescription.StrokeDescription(path(other), 0, ms, false));
            if (!goesOn) last = null;
            sent = dispatchGesture(all.build(), new GestureResultCallback() {
                @Override public void onCompleted(GestureDescription gesture) {
                    Sharing.played(true);
                    ended();
                    // A browser describes its page only after somebody asked, which takes a moment.
                    if (!goesOn && Build.VERSION.SDK_INT < 33) main.postDelayed(Control.this::prepare, 200);
                }
                @Override public void onCancelled(GestureDescription gesture) {
                    // Someone at the phone touched it, or Android gave up on it and left the finger there.
                    if (goesOn) lift();
                    Sharing.played(false);
                    ended();
                }
            }, main);
        } catch (RuntimeException e) {
            // Such as a point outside of a screen that was just folded.
        }
        if (sent) ++moving;
        else {
            if (!begins) lift();
            last = null;
            Sharing.played(false);
        }
    }

    // A key or a button. The next one comes after typed().
    private static void soon(final Consumer<Control> what) {
        final Control now = here;
        final int mine = round;
        if (now == null) {
            Sharing.typed();
            return;
        }
        now.main.post(() -> {
            try {
                now.turn = mine;
                if (!now.over(mine)) what.accept(now);
            } catch (RuntimeException e) {
                // The window with the field closed meanwhile, or this phone has no such button.
            }
            Sharing.typed();
        });
    }

    public static void write(final String text) {soon(now -> now.type(text, 0, 0));}
    public static void press(final int key, final int meta) {soon(now -> now.type("", key, meta));}
    public static void act(final int what) {soon(now -> now.button(what));}

    private void type(String text, int key, int meta) {
        if (woke()) return;
        if (Build.VERSION.SDK_INT >= 33 && editor(text, key, meta)) return;
        if (field(text, key, meta)) return;
        // Nothing to type into. Arrows and Enter then move from one thing to the next.
        if (Build.VERSION.SDK_INT < 33 || meta != 0 || over(turn)) return;
        if (key >= KeyEvent.KEYCODE_DPAD_UP && key <= KeyEvent.KEYCODE_DPAD_RIGHT) performGlobalAction(GLOBAL_ACTION_DPAD_UP + key - KeyEvent.KEYCODE_DPAD_UP);
        else if (key == KeyEvent.KEYCODE_ENTER) performGlobalAction(GLOBAL_ACTION_DPAD_CENTER);
    }

    // Since Android 13: as a keyboard would do it.
    private boolean editor(String text, int key, int meta) {
        if (Build.VERSION.SDK_INT < 33) return false;
        final InputMethod method = getInputMethod();
        final InputMethod.AccessibilityInputConnection line = method == null || !method.getCurrentInputStarted() ? null : method.getCurrentInputConnection();
        if (line == null) return false;
        if (key == 0) {
            line.commitText(text, 1, null);
            return true;
        }
        final EditorInfo about = method.getCurrentInputEditorInfo();
        if (key == KeyEvent.KEYCODE_ENTER && meta == 0 && about != null && (about.imeOptions & EditorInfo.IME_FLAG_NO_ENTER_ACTION) == 0) {
            final int action = about.imeOptions & EditorInfo.IME_MASK_ACTION;
            if (action != EditorInfo.IME_ACTION_NONE && action != EditorInfo.IME_ACTION_UNSPECIFIED) {
                line.performEditorAction(action);
                return true;
            }
        }
        final long now = SystemClock.uptimeMillis();
        line.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, key, 0, meta));
        line.sendKeyEvent(new KeyEvent(now, now, KeyEvent.ACTION_UP, key, 0, meta));
        return true;
    }

    private void prepare() {
        try {
            turn = round;
            typing = focused();
        } catch (RuntimeException e) {
            typing = null;
        }
    }

    // The text field that someone is in, or nothing. It can take a while to look
    // for it, and nobody waits for that once everything has to stop.
    private AccessibilityNodeInfo focused() {
        if (typing != null && typing.refresh() && typing.isFocused() && typing.isEditable()) return typing;
        AccessibilityNodeInfo top = findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
        if (top != null && top.isEditable()) return top;
        // The fields of a web page are inside of the view that has the focus.
        final ArrayDeque<AccessibilityNodeInfo> left = new ArrayDeque<>();
        if (top == null) top = getRootInActiveWindow();
        if (top != null) left.add(top);
        for (int looked = 0; !left.isEmpty() && looked < 1000 && !over(turn); ++looked) {
            final AccessibilityNodeInfo one = left.poll();
            if (one.isFocused() && one.isEditable()) return one;
            for (int i = 0; i < one.getChildCount(); ++i) {
                final AccessibilityNodeInfo child = one.getChild(i);
                if (child != null) left.add(child);
            }
        }
        return null;
    }

    // Before that an app can only replace all of the text.
    private boolean field(String text, int key, int meta) {
        final AccessibilityNodeInfo field = typing = focused();
        if (field == null || over(turn)) return false;
        if ((meta & KeyEvent.META_CTRL_ON) != 0) {
            final int action = key == KeyEvent.KEYCODE_V ? AccessibilityNodeInfo.ACTION_PASTE : key == KeyEvent.KEYCODE_C ? AccessibilityNodeInfo.ACTION_COPY :
                               key == KeyEvent.KEYCODE_X ? AccessibilityNodeInfo.ACTION_CUT : 0;
            if (action != 0) {
                mineIn = null;
                return field.performAction(action);
            }
        }
        final CharSequence shown = field.isShowingHintText() ? null : field.getText();
        String now = shown == null ? "" : shown.toString();
        int from = field.getTextSelectionStart(), to = field.getTextSelectionEnd();
        final boolean same = field.equals(mineIn);
        if (same && (SystemClock.uptimeMillis() - mineAt < 1500 || (field.isPassword() && now.length() == mine.length()))) {
            now = mine;
            from = mineFrom;
            to = mineTo;
        } else if (field.isPassword()) now = ""; // Nobody can tell what the dots stand for, so it starts over.
        if (from < 0 || to < 0 || from > now.length() || to > now.length()) from = to = now.length();
        final String next = Sharing.edited(now, from, to, field.isMultiLine(), text, key, meta);
        if (next == null) {
            return key == KeyEvent.KEYCODE_ENTER && Build.VERSION.SDK_INT >= 30 &&
                   field.performAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.getId());
        }
        // Two numbers for the selection, then the text.
        final int one = next.indexOf(' '), two = next.indexOf(' ', one + 1);
        final String after = next.substring(two + 1);
        final Bundle what = new Bundle();
        if (!after.equals(now)) {
            what.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, after);
            if (!field.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, what)) return false;
        }
        mineIn = field;
        mine = after;
        mineFrom = Integer.parseInt(next.substring(0, one));
        mineTo = Integer.parseInt(next.substring(one + 1, two));
        mineAt = SystemClock.uptimeMillis();
        final Bundle where = new Bundle();
        where.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, mineFrom);
        where.putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, mineTo);
        field.performAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, where);
        return true;
    }

    // A button of the phone, numbered as in src/phonehost.h.
    private void button(int what) {
        if (what < 5 && woke()) return;
        if (what >= 1 && what <= 4) performGlobalAction(new int[] {GLOBAL_ACTION_BACK, GLOBAL_ACTION_HOME, GLOBAL_ACTION_RECENTS, GLOBAL_ACTION_NOTIFICATIONS}[what - 1]);
        else if (what == 7) performGlobalAction(GLOBAL_ACTION_LOCK_SCREEN);
        else {
            final AudioManager sound = getSystemService(AudioManager.class);
            if (sound != null) sound.adjustSuggestedStreamVolume(what == 5 ? AudioManager.ADJUST_RAISE : AudioManager.ADJUST_LOWER,
                    AudioManager.USE_DEFAULT_STREAM_TYPE, AudioManager.FLAG_SHOW_UI);
        }
    }
}
