package io.github.dezer04.b4s;

import android.app.Application;
import android.content.ComponentCallbacks2;

import io.github.dezer04.b4s.art.ArtExtractor;
import io.github.dezer04.b4s.art.ArtStore;

/**
 * B4S, 2026-12-10 (agent I18N): the launcher's language (Lang) at each process's start, the launcher's and the game's
 * (":game"), before any activity, service or receiver runs: the code without a Context of its own reads its texts from it.
 * B4S, 2026-12-10 (agent LAUNCHER2-ART): the chosen game for the art package (GameArt.GAME), and memory pressure for it:
 * the extraction stops and the decoded pictures are let go (ArtExtractor, ArtStore).
 */
public final class B4SApp extends Application {
    @Override
    public void onCreate() {
        super.onCreate();
        Lang.init(this, Lang.mainProcess(this));
        ArtExtractor.install(GameArt.GAME);
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        ArtExtractor.onTrimMemory(level);
        ArtStore.onTrimMemory(level);
    }

    @Override
    public void onLowMemory() {
        super.onLowMemory();
        ArtExtractor.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_COMPLETE);
        ArtStore.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_COMPLETE);
    }
}
