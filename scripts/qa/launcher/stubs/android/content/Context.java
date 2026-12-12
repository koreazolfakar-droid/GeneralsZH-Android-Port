package android.content;

/** Host stub: the Context calls DeviceProfile and Preflight make. */
public abstract class Context {
    public static final String ACTIVITY_SERVICE = "activity";
    public static final String POWER_SERVICE = "power";

    public abstract Object getSystemService(String name);

    public abstract <T> T getSystemService(Class<T> serviceClass);

    public abstract Intent registerReceiver(Object receiver, IntentFilter filter);

    public abstract String getString(int resId);

    public abstract String getString(int resId, Object... formatArgs);

    public abstract java.io.File getFilesDir();

    public abstract java.io.File getCacheDir();
}
