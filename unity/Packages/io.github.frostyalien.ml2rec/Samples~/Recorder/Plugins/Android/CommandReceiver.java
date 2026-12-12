package io.github.frostyalien.ml2rec.samples;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * Keeps the commands sent over adb with {@code am broadcast} until the sample takes them. A broadcast
 * reaches the running app without pausing it, which a second {@code am start} does. Only a sender
 * holding {@code DUMP} is heard: adb's shell holds it, and apps cannot, so no other app on the headset
 * can start, stop or discard a recording.
 */
public final class CommandReceiver extends BroadcastReceiver {
    public static final String ACTION = "io.github.frostyalien.ml2rec.COMMAND";

    private static final ConcurrentLinkedQueue<Bundle> commands = new ConcurrentLinkedQueue<>();
    private static CommandReceiver registered;

    /** Listens for the app's lifetime. Later calls do nothing. */
    public static synchronized void register(Context context) {
        if (registered != null) return;
        registered = new CommandReceiver();
        context.getApplicationContext()
                .registerReceiver(registered, new IntentFilter(ACTION), Manifest.permission.DUMP, null);
    }

    /** The extras of the oldest command not taken yet, or null. Any thread. */
    public static Bundle next() {
        return commands.poll();
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        Bundle extras = intent.getExtras();
        if (extras != null) {
            commands.add(extras);
            // Acknowledge ordered broadcasts (adb am broadcast) so callers can retry during cold start.
            if (isOrderedBroadcast()) setResultCode(Activity.RESULT_OK);
        }
    }
}
