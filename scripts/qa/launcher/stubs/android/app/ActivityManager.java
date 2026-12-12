package android.app;

/** Host stub: only what DeviceProfile reads. Values come from system properties set by the test. */
public class ActivityManager {
    public static class MemoryInfo {
        public long totalMem;
    }

    public void getMemoryInfo(MemoryInfo info) {
        info.totalMem = Long.getLong("stub.totalMem", 0L);
    }
}
