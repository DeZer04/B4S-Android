package io.github.dezer04.b4s;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.util.Log;
import android.widget.Toast;

/**
 * B4S, 2026-12-08 (after the sibling port's UpdateReceiver): hears what the system did with an update Updater committed.
 * The system's confirmation is shown; on success Android replaces the app, which ends this process; a failure or the
 * player's own Cancel closes the update sheet (UpdateFlow.installEnded) with a short message (update_*: B4SApp has set the
 * launcher's language in this process, Lang).
 */
public final class UpdateReceiver extends BroadcastReceiver {
    @Override
    @SuppressWarnings("deprecation")
    public void onReceive(Context context, Intent intent) {
        final int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            // The system's install confirmation (Android asks unless this app installed the one in place).
            final Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
            if (confirm == null) return;
            confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            try {
                context.startActivity(confirm);
            } catch (RuntimeException e) {
                Log.w(Updater.TAG, "install confirmation: " + e);
                Toast.makeText(context, Lang.t(R.string.update_confirm_unavailable), Toast.LENGTH_LONG).show();
                UpdateFlow.installEnded();
            }
            return;
        }
        if (status == PackageInstaller.STATUS_SUCCESS) return;
        final String message = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
        Log.w(Updater.TAG, "install ended: status " + status + (message != null ? ", " + message : ""));
        final String text;
        if (status == PackageInstaller.STATUS_FAILURE_ABORTED) {
            text = Lang.t(R.string.update_cancelled); // the player's own Cancel is no error
        } else if (status == PackageInstaller.STATUS_FAILURE_CONFLICT || status == PackageInstaller.STATUS_FAILURE_INCOMPATIBLE) {
            text = message != null ? Lang.t(R.string.update_not_installed_conflict_because, message)
                    : Lang.t(R.string.update_not_installed_conflict);
        } else if (status == PackageInstaller.STATUS_FAILURE_STORAGE) {
            text = Lang.t(R.string.update_not_installed_storage);
        } else {
            text = message != null ? Lang.t(R.string.update_not_installed_because, message)
                    : Lang.t(R.string.update_not_installed_status, status);
        }
        Toast.makeText(context, text, Toast.LENGTH_LONG).show();
        UpdateFlow.installEnded();
    }
}
