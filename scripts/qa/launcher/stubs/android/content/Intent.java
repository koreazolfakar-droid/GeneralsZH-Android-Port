package android.content;

import java.util.HashMap;
import java.util.Map;

/** Host stub: an intent is a bag of int extras here. */
public class Intent {
    public static final String ACTION_BATTERY_CHANGED = "android.intent.action.BATTERY_CHANGED";

    private final Map<String, Integer> extras = new HashMap<>();

    public Intent putExtra(String name, int value) {
        extras.put(name, value);
        return this;
    }

    public int getIntExtra(String name, int defaultValue) {
        Integer v = extras.get(name);
        return v == null ? defaultValue : v;
    }
}
