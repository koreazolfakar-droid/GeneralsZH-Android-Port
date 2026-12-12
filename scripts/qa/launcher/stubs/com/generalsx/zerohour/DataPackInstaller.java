package com.generalsx.zerohour;

import java.io.File;

/** Host stub: OptionsIni.file() resolves against the test's temporary folder. */
final class DataPackInstaller {
    private DataPackInstaller() {}

    static File userDataDir() {
        return new File(System.getProperty("stub.userDataDir", "."));
    }
}
