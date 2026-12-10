package io.github.dezer04.b4s;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.os.Process;
import android.util.Log;

/**
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 2; the sibling port's GameSessionService, same
 * author): a foreground service in the game's process (":game") for as long as the game runs, so a game left in the
 * background stays a foreground-service process instead of a cached one. The game takes several GB, and Android ends
 * cached processes first: the sibling port saw HyperOS (Poco X6) end its paused game within seconds of the player opening
 * another app, three times in one evening, before it had this. It lessens that, it does not end it: with memory very low
 * the process can still go. The audio and the presenter already stop in the background, so it costs no battery.
 *
 * <p>Its notification ("Game berjalan") brings the game back. It needs no permission to keep the service: on Android 13 and
 * later without notifications allowed (LauncherActivity.askNotifications) it is simply not shown. Swiping the game out of
 * Recents still ends it (onTaskRemoved), as it did when nothing kept the process. Nothing native is touched here, apart
 * from giving the movies' decoders back just before that end (B4S, 2026-12-09).
 */
public final class GameSessionService extends Service {
    private static final String TAG = "B4S";
    private static final String CHANNEL = "game_session";
    private static final int NOTIFICATION_ID = 1;

    /** From GameActivity's first onResume, while the game is on screen (a start from the background is refused). */
    static void start(Context context) {
        try {
            context.startForegroundService(new Intent(context, GameSessionService.class));
        } catch (RuntimeException e) {
            Log.w(TAG, "could not start the game session service", e);
        }
    }

    static void stop(Context context) {
        try {
            context.stopService(new Intent(context, GameSessionService.class));
        } catch (RuntimeException e) {
            Log.w(TAG, "could not stop the game session service", e);
        }
    }

    /** B4S, 2026-12-10 (agent I18N): the launcher's language for this service's texts (Lang). */
    @Override
    protected void attachBaseContext(android.content.Context base) {
        super.attachBaseContext(Lang.wrap(base));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                startForeground(NOTIFICATION_ID, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            } else {
                startForeground(NOTIFICATION_ID, notification());
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "game session service could not go to the foreground", e);
            stopSelf();
        }
        // Not restarted on its own: the game's process ends with the game.
        return START_NOT_STICKY;
    }

    private Notification notification() {
        final NotificationManager nm = getSystemService(NotificationManager.class);
        // B4S, 2026-12-10 (agent I18N): made again each time, so its name follows the launcher's language (Android only
        // updates the name and description of a channel that exists; its importance stays the player's).
        if (nm != null) {
            final NotificationChannel channel = new NotificationChannel(CHANNEL, Lang.t(R.string.notif_game_running),
                    NotificationManager.IMPORTANCE_LOW);
            channel.setDescription(Lang.t(R.string.notif_game_running_channel_about));
            channel.setShowBadge(false);
            nm.createNotificationChannel(channel);
        }
        // The running game (GameActivity is singleTask in this process): back as it was.
        final Intent open = new Intent(this, GameActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        final PendingIntent tap = PendingIntent.getActivity(this, 0, open,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        return new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_play)
                .setContentTitle(Lang.t(R.string.notif_game_running))
                .setContentText(Lang.t(R.string.notif_game_running_text))
                .setContentIntent(tap)
                .setOngoing(true)
                .setShowWhen(false)
                .setCategory(Notification.CATEGORY_SERVICE)
                .build();
    }

    /**
     * Swiped out of Recents: the game ends as before. A process with a foreground service outlives its removed task, and
     * the runtime starts only once per process, so the next start would find it. Noted first, so the launcher does not
     * take this kill for a crash (CrashReport).
     */
    @Override
    public void onTaskRemoved(Intent rootIntent) {
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
        CrashReport.leavingOnPurpose(this, Process.myPid());
        // B4S, 2026-12-09: the movies' hardware decoders given back before the kill (GameActivity.nativeReleaseMedia).
        GameActivity.releaseMedia();
        Process.killProcess(Process.myPid());
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
