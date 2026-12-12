package android.os;

/** Host stub: the JVM can answer the one question Preflight asks. */
public class StatFs {
    private final java.io.File path;

    public StatFs(String path) {
        this.path = new java.io.File(path);
    }

    public long getAvailableBytes() {
        return path.getUsableSpace();
    }
}
