package com.generalsx.zerohour;

import android.content.Context;
import java.io.File;

/** Host stub: the two game-folder questions Preflight.run() asks. */
final class SetupActivity {
    private SetupActivity() {}

    static String getSavedGamePath(Context ctx) {
        return System.getProperty("stub.gamePath");
    }

    static boolean isValidGameFolder(File dir) {
        return dir.isDirectory();
    }
}
