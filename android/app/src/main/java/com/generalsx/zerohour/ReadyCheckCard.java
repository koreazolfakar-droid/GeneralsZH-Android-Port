package com.generalsx.zerohour;

import android.app.Activity;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.util.List;

/**
 * The Home tab's "Ready check": every Preflight check as one line, with the fix next to it.
 *
 * GeneralsX @feature Claude 12/12/2026 Shows the same checks Play runs (Preflight), so whatever
 * would interrupt a launch is visible, and fixable, before the player presses Play.
 */
final class ReadyCheckCard {

    interface Host {
        void pickGameFolder();
        void openPerformance();
        /** False while an update download is running: its partial files are not leftovers yet. */
        boolean mayClean();
    }

    private final Activity activity;
    private final Host host;
    private LinearLayout body;
    private TextView summary;

    ReadyCheckCard(Activity activity, Host host) {
        this.activity = activity;
        this.host = host;
    }

    void build(LinearLayout page) {
        LinearLayout card = UiKit.card(page);
        summary = UiKit.sectionHeader(card, R.drawable.ic_gzh_check, activity.getString(R.string.launcher_ready_title), true);
        body = new LinearLayout(activity);
        body.setOrientation(LinearLayout.VERTICAL);
        card.addView(body, new LinearLayout.LayoutParams(-1, -2));
        refresh();
    }

    void refresh() {
        if (body == null) return;
        body.removeAllViews();
        List<Preflight.Check> checks = Preflight.run(activity, DeviceProfile.readStatus(activity));
        Preflight.Level worst = Preflight.worst(checks);
        summary.setText(worst == Preflight.Level.OK ? R.string.launcher_ready_all_good
            : worst == Preflight.Level.BLOCK ? R.string.launcher_ready_blocked : R.string.launcher_ready_warnings);
        summary.setTextColor(UiKit.color(activity, levelColor(worst)));
        for (Preflight.Check check : checks) addRow(check);
    }

    private void addRow(Preflight.Check check) {
        LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, UiKit.dp(activity, 8), 0, UiKit.dp(activity, 2));

        TextView text = new TextView(activity);
        text.setText(activity.getString(check.titleRes) + " · " + check.detail);
        text.setTextColor(UiKit.color(activity, R.color.gzh_on_surface));
        text.setTextSize(14);
        Drawable icon = activity.getDrawable(check.level == Preflight.Level.OK ? R.drawable.ic_gzh_check : R.drawable.ic_gzh_info);
        if (icon != null) {
            int size = UiKit.dp(activity, 18);
            icon.setBounds(0, 0, size, size);
            icon.setTint(UiKit.color(activity, levelColor(check.level)));
            text.setCompoundDrawablesRelative(icon, null, null, null);
            text.setCompoundDrawablePadding(UiKit.dp(activity, 8));
        }
        row.addView(text, new LinearLayout.LayoutParams(0, -2, 1));

        int label = actionLabel(check.action);
        if (label != 0 && (check.action != Preflight.Action.CLEAN || host.mayClean())) {
            TextView action = new TextView(activity);
            action.setText(label);
            action.setTypeface(Typeface.DEFAULT_BOLD);
            action.setTextColor(UiKit.color(activity, R.color.gzh_primary));
            action.setPadding(UiKit.dp(activity, 12), UiKit.dp(activity, 8), UiKit.dp(activity, 4), UiKit.dp(activity, 8));
            action.setClickable(true);
            action.setFocusable(true);
            action.setOnClickListener(v -> run(check.action));
            row.addView(action, new LinearLayout.LayoutParams(-2, -2));
        }
        body.addView(row, new LinearLayout.LayoutParams(-1, -2));
    }

    private void run(Preflight.Action action) {
        switch (action) {
            case PICK_FOLDER:
                host.pickGameFolder();
                break;
            case OPEN_PERFORMANCE:
                host.openPerformance();
                break;
            case CLEAN:
                long freed = Preflight.cleanTemporaryFiles(activity);
                Toast.makeText(activity, activity.getString(R.string.preflight_cleaned, Preflight.formatSize(freed)),
                    Toast.LENGTH_LONG).show();
                refresh();
                break;
            default:
                break;
        }
    }

    static int actionLabel(Preflight.Action action) {
        switch (action) {
            case PICK_FOLDER: return R.string.preflight_action_fix_folder;
            case CLEAN: return R.string.preflight_action_clean;
            case OPEN_PERFORMANCE: return R.string.preflight_action_performance;
            default: return 0;
        }
    }

    static int levelColor(Preflight.Level level) {
        switch (level) {
            case BLOCK: return R.color.gzh_status_error;
            case WARN: return R.color.gzh_status_warn;
            default: return R.color.gzh_status_ok;
        }
    }
}
