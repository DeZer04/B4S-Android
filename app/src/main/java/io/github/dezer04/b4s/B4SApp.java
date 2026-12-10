package io.github.dezer04.b4s;

import android.app.Application;

/**
 * B4S, 2026-12-10 (agent I18N): the launcher's language (Lang) at each process's start, the launcher's and the game's
 * (":game"), before any activity, service or receiver runs: the code without a Context of its own reads its texts from it.
 */
public final class B4SApp extends Application {
    @Override
    public void onCreate() {
        super.onCreate();
        Lang.init(this, Lang.mainProcess(this));
    }
}
