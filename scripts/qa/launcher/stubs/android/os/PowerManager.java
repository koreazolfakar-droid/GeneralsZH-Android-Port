package android.os;

/** Host stub: values come from system properties set by the test. */
public class PowerManager {
    public boolean isPowerSaveMode() {
        return Boolean.getBoolean("stub.powerSave");
    }

    public int getCurrentThermalStatus() {
        return Integer.getInteger("stub.thermal", 0);
    }

    public float getThermalHeadroom(int forecastSeconds) {
        return Float.parseFloat(System.getProperty("stub.headroom", "NaN"));
    }
}
