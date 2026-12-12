package android.os;

/** Host stub. */
public class Build {
    public static final String HARDWARE = "host";
    public static final String SOC_MANUFACTURER = "Host";
    public static final String SOC_MODEL = "Stub";

    public static class VERSION {
        public static final int SDK_INT = Integer.getInteger("stub.sdk", 35);
        public static final int MEDIA_PERFORMANCE_CLASS = Integer.getInteger("stub.perfClass", 0);
    }
}
