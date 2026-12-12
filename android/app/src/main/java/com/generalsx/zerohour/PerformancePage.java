package com.generalsx.zerohour;

import android.app.Activity;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import com.google.android.material.materialswitch.MaterialSwitch;

import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/**
 * The top of the Performance tab: what the device is, the one-tap optimization, the power mode,
 * the dynamic resolution and the device's live temperature and battery.
 *
 * GeneralsX @feature Claude 12/12/2026 Its own class, not more of SetupActivity: the activity
 * builds the pages around it (simulation rate, upscaler, render backend) and hands it the few
 * things only the activity knows through {@link Host}.
 */
final class PerformancePage {

    interface Host {
        int[] screenSize();
        String gpuName();
        String renderBackend();
        int currentUpscale();
        void applyUpscale(int index);
        boolean writeOptions(Map<String, String> changes);
        /** Rebuilds the tab so every card shows the new state. */
        void reopen();
    }

    private final Activity activity;
    private final Host host;
    private TextView temperature, battery, saver;

    PerformancePage(Activity activity, Host host) {
        this.activity = activity;
        this.host = host;
    }

    void build(LinearLayout page) {
        buildDeviceCard(page);
        buildPowerCard(page);
        buildStatusCard(page);
        refreshStatus();
    }

    // ------------------------------------------------------------ this device

    private void buildDeviceCard(LinearLayout page) {
        int[] screen = host.screenSize();
        DeviceProfile.Hardware hw = DeviceProfile.detect(activity, host.gpuName(), screen[0], screen[1]);
        DeviceProfile.Recommendation rec = DeviceProfile.recommendFor(hw);

        LinearLayout card = UiKit.card(page);
        TextView tierView = UiKit.sectionHeader(card, R.drawable.ic_gzh_chip,
            s(R.string.perf_card_device), true);
        tierView.setText(s(tierLabel(rec.tier)));

        if (!hw.soc.isEmpty()) UiKit.supporting(card, s(R.string.perf_device_soc, hw.soc));
        if (!hw.gpu.isEmpty()) UiKit.supporting(card, s(R.string.perf_device_gpu, hw.gpu));
        if (hw.ramMb > 0) UiKit.supporting(card, s(R.string.perf_device_memory, Preflight.formatSize(hw.ramMb * 1024L * 1024L)));
        UiKit.supporting(card, hw.maxFreqMhz > 0
            ? activity.getString(R.string.perf_device_cpu, hw.cores, hw.maxFreqMhz / 1000.0)
            : activity.getString(R.string.perf_device_cpu_cores, hw.cores));
        UiKit.supporting(card, activity.getString(R.string.perf_device_screen, hw.screenW, hw.screenH));

        UiKit.chip(card, R.drawable.ic_gzh_bolt, activity.getString(R.string.perf_recommended,
                powerLabel(rec.powerMode), upscaleLabel(rec.upscaleIndex)),
            R.color.gzh_on_primary_container, R.color.gzh_primary_container);

        boolean matches = rec.powerMode.equals(DeviceProfile.readPowerMode())
            && rec.upscaleIndex == host.currentUpscale()
            && rec.dynamicResolution == DeviceProfile.readDynamicResolution();
        if (matches) {
            UiKit.supporting(card, s(R.string.perf_settings_match));
        }
        UiKit.button(card, matches ? UiKit.BTN_TONAL : UiKit.BTN_PRIMARY, R.drawable.ic_gzh_bolt,
            s(R.string.perf_button_optimize), () -> applyRecommendation(rec));

        String gpu = hw.gpu.toLowerCase(Locale.ROOT);
        if ("vulkan".equals(host.renderBackend()) && (gpu.contains("powervr") || gpu.contains("xclipse"))) {
            UiKit.helpText(card, s(R.string.perf_backend_advice));
        }
    }

    private void applyRecommendation(DeviceProfile.Recommendation rec) {
        host.applyUpscale(rec.upscaleIndex);
        Map<String, String> change = new LinkedHashMap<>();
        change.put("GXPowerMode", rec.powerMode);
        change.put("GXDynamicResolution", rec.dynamicResolution ? "on" : "off");
        if (host.writeOptions(change)) {
            Toast.makeText(activity, R.string.perf_optimized_toast, Toast.LENGTH_LONG).show();
        }
        host.reopen();
    }

    // ------------------------------------------------------------ power mode

    private static final String[] MODES = {
        DeviceProfile.POWER_PERFORMANCE, DeviceProfile.POWER_BALANCED, DeviceProfile.POWER_BATTERY
    };

    private void buildPowerCard(LinearLayout page) {
        LinearLayout card = UiKit.card(page);
        TextView value = UiKit.sectionHeader(card, R.drawable.ic_gzh_bolt, s(R.string.perf_card_power), true);
        String current = DeviceProfile.readPowerMode();
        value.setText(powerLabel(current));

        int index = 1;
        CharSequence[] labels = new CharSequence[MODES.length];
        for (int i = 0; i < MODES.length; i++) {
            labels[i] = powerLabel(MODES[i]);
            if (MODES[i].equals(current)) index = i;
        }
        // Filled in once the line under the buttons exists; the callback only runs on a tap.
        final TextView[] description = new TextView[1];
        UiKit.segmented(card, labels, index, picked -> {
            String mode = MODES[picked];
            if (mode.equals(DeviceProfile.readPowerMode())) return;
            Map<String, String> change = new LinkedHashMap<>();
            change.put("GXPowerMode", mode);
            if (host.writeOptions(change)) {
                value.setText(powerLabel(mode));
                description[0].setText(powerDescription(mode));
                Toast.makeText(activity, R.string.perf_toast_power_saved, Toast.LENGTH_LONG).show();
            }
        });
        description[0] = UiKit.supporting(card, powerDescription(current));

        int system = DeviceProfile.systemGameMode(activity);
        if (system == 2 || system == 3) {
            UiKit.helpText(card, activity.getString(R.string.perf_power_system_override,
                powerLabel(DeviceProfile.effectivePowerMode(system, current))));
        }

        MaterialSwitch dynres = UiKit.switchRow(card, s(R.string.perf_dynres_title), s(R.string.perf_dynres_desc));
        dynres.setChecked(DeviceProfile.readDynamicResolution());
        dynres.setOnCheckedChangeListener((button, on) -> {
            Map<String, String> change = new LinkedHashMap<>();
            change.put("GXDynamicResolution", on ? "on" : "off");
            host.writeOptions(change);
        });
    }

    // ------------------------------------------------------------ live status

    private void buildStatusCard(LinearLayout page) {
        LinearLayout card = UiKit.card(page);
        UiKit.sectionHeader(card, R.drawable.ic_gzh_thermo, s(R.string.perf_card_status), false);
        temperature = UiKit.body(card, "");
        battery = UiKit.supporting(card, "");
        saver = UiKit.supporting(card, s(R.string.perf_status_saver));
        UiKit.helpText(card, s(R.string.perf_status_help));
    }

    /** Re-reads temperature and battery; cheap enough for every onResume. */
    void refreshStatus() {
        if (temperature == null) return;
        DeviceProfile.Status st = DeviceProfile.readStatus(activity);
        int text;
        int color;
        if (st.hot()) {
            text = R.string.perf_status_temp_hot;
            color = R.color.gzh_status_error;
        } else if (st.warm()) {
            text = R.string.perf_status_temp_warm;
            color = R.color.gzh_status_warn;
        } else if (st.thermal == DeviceProfile.THERMAL_UNKNOWN) {
            text = R.string.perf_status_temp_unknown;
            color = R.color.gzh_on_surface_variant;
        } else {
            text = R.string.perf_status_temp_cool;
            color = R.color.gzh_status_ok;
        }
        temperature.setText(text);
        temperature.setTextColor(UiKit.color(activity, color));
        if (st.batteryPercent >= 0) {
            battery.setText(activity.getString(st.charging
                ? R.string.perf_status_battery_charging : R.string.perf_status_battery, st.batteryPercent));
            battery.setVisibility(android.view.View.VISIBLE);
        } else {
            battery.setVisibility(android.view.View.GONE);
        }
        saver.setVisibility(st.powerSave ? android.view.View.VISIBLE : android.view.View.GONE);
    }

    // ------------------------------------------------------------ labels

    private String s(int res) {
        return activity.getString(res);
    }

    private String s(int res, Object arg) {
        return activity.getString(res, arg);
    }

    static int tierLabel(DeviceProfile.Tier tier) {
        switch (tier) {
            case HIGH: return R.string.perf_tier_high;
            case MID: return R.string.perf_tier_mid;
            default: return R.string.perf_tier_low;
        }
    }

    String powerLabel(String mode) {
        if (DeviceProfile.POWER_PERFORMANCE.equals(mode)) return s(R.string.perf_power_performance);
        if (DeviceProfile.POWER_BATTERY.equals(mode)) return s(R.string.perf_power_battery);
        return s(R.string.perf_power_balanced);
    }

    private String powerDescription(String mode) {
        if (DeviceProfile.POWER_PERFORMANCE.equals(mode)) return s(R.string.perf_power_performance_desc);
        if (DeviceProfile.POWER_BATTERY.equals(mode)) return s(R.string.perf_power_battery_desc);
        return s(R.string.perf_power_balanced_desc);
    }

    private String upscaleLabel(int index) {
        switch (index) {
            case DeviceProfile.UPSCALE_ULTRA: return s(R.string.setup_upscale_ultra_short);
            case DeviceProfile.UPSCALE_QUALITY: return s(R.string.setup_upscale_quality_short);
            default: return s(R.string.setup_upscale_off_short);
        }
    }
}
