package android.app;

/** Host stub for DeviceProfile.systemGameMode(). */
public class GameManager {
    public int getGameMode() {
        return Integer.getInteger("stub.gameMode", 0);
    }
}
