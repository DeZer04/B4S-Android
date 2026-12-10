package io.github.dezer04.b4s;

import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * B4S, 2026-12-08 (docs/research/fitur-tambahan-2026-12-08.md, quick win 3; after the sibling port's GamepadButtons, same
 * author): Pengaturan › Kontrol › Tombol gamepad, which gamepad button presses each PS4 button. Tap a PS4 button, then press
 * the gamepad button for it; a gamepad button another PS4 button had goes over to this one, and that one gets this one's old
 * button(s) (a swap). Written as the PC port's lines pad.<input>=<SDL gamepad button names> into /sdcard/B4S/basara.ini
 * (AppFiles.configFile), only for the buttons that differ from the runtime's defaults; the rest of the file stays as it is.
 * The runtime reads them once, when the game starts (runtime/pcport/runtime_pad.c load_bindings, through BB_CONFIG:
 * GameActivity.prepareEnvironment), for every gamepad. The on-screen controls and the in-game menu's L3+R3 are not
 * affected. "Reset ke bawaan" removes every pad.* line again.
 */
final class GamepadButtons {
    /**
     * The PS4 buttons in the list's order: the runtime's input name (runtime_pad.c input_names), the name shown, and the
     * runtime's default (bind_defaults; SDL's names, "back,touchpad": two buttons). touchpad_right is left out.
     * B4S, 2026-12-10 (agent I18N): a name null here is a string resource (label: L3, R3 and the D-pad, as name() has them).
     */
    private static final String[][] INPUTS = {
            {"cross", "× (Cross)", "a"}, {"circle", "○ (Circle)", "b"}, {"square", "□ (Square)", "x"},
            {"triangle", "△ (Triangle)", "y"}, {"l1", "L1", "leftshoulder"}, {"r1", "R1", "rightshoulder"},
            {"l2", "L2", "lefttrigger"}, {"r2", "R2", "righttrigger"}, {"l3", null, "leftstick"},
            {"r3", null, "rightstick"}, {"options", "OPTIONS", "start"},
            {"touchpad", "TOUCHPAD", "back,touchpad"}, {"up", null, "dpup"}, {"down", null, "dpdown"},
            {"left", null, "dpleft"}, {"right", null, "dpright"},
    };
    /** runtime_pad.c MAX_BIND: at most this many gamepad buttons per PS4 button. */
    private static final int MAX_BIND = 4;
    // The file's own comment (a config file, as env.txt: not translated).
    private static final String HEADER = "# B4S: tombol gamepad dari Pengaturan › Kontrol › Tombol gamepad "
            + "(pad.<tombol PS4>=<nama tombol SDL>), dibaca saat game dimulai.";

    private final LauncherActivity a;
    private final Runnable changed;
    /** Something was written while this list was open (Selesai offers to close a game still running). */
    private boolean edited;

    GamepadButtons(LauncherActivity activity, Runnable changed) {
        a = activity;
        this.changed = changed;
    }

    /** One line for the Pengaturan row: the defaults, or how many PS4 buttons were set. */
    static String summary() {
        final Map<String, List<String>> map = load();
        int set = 0;
        for (String[] in : INPUTS) {
            if (!map.get(in[0]).equals(defaults(in))) set++;
        }
        return set == 0 ? Lang.t(R.string.pad_summary_default) : Lang.t(R.string.pad_summary_changed, set);
    }

    /** The list of PS4 buttons; a tap on one asks for its gamepad button. */
    void show() {
        if (!AppFiles.hasFileAccess()) {
            Toast.makeText(a, Lang.t(R.string.pad_needs_access, AppFiles.configFile()), Toast.LENGTH_LONG).show();
            return;
        }
        final Map<String, List<String>> map = load();
        final Sheet sheet = new Sheet(a, Lang.t(R.string.pad_title), Lang.t(R.string.pad_sheet_about));
        for (String[] in : INPUTS) {
            final List<String> now = map.get(in[0]);
            sheet.action(label(in) + (now.equals(defaults(in)) ? "" : "  ·  " + Lang.t(R.string.pad_changed)), names(now), false,
                    false, () -> ask(in));
        }
        sheet.note(Lang.t(R.string.pad_saved_in, AppFiles.configFile()));
        sheet.action(Lang.t(R.string.common_done), null, true, false, this::done);
        sheet.action(Lang.t(R.string.pad_reset_default), null, false, true, () -> {
            write(defaultMap());
            show();
        });
        sheet.onCancel(this::done);
        sheet.show();
    }

    /** Selesai or Back: a change while a game still runs in the background asks to close it (that one keeps the old buttons). */
    private void done() {
        if (!edited) return;
        edited = false;
        a.settingChangedNeedsRestart(Lang.t(R.string.pad_title));
    }

    /** "Tekan tombol gamepad": the next gamepad button (a trigger or a D-pad hat too) goes to `in`. */
    private void ask(String[] in) {
        final Sheet sheet = new Sheet(a, Lang.t(R.string.pad_press_title), Lang.t(R.string.pad_press_about, label(in),
                names(load().get(in[0]))));
        final boolean[] done = {false};
        final java.util.function.Consumer<String> pick = button -> {
            if (done[0]) return;
            done[0] = true;
            assign(in[0], button);
            sheet.dismiss();
        };
        sheet.onGamepad((dialog, keyCode, event) -> {
            // Cheap USB pads send their keys with the keyboard source: the device's sources count too.
            if (!fromGamepad(event.getSource()) && !fromGamepad(deviceSources(event.getDevice()))) return false;
            final String button = keyButton(keyCode);
            if (button == null) return false;
            if (event.getAction() == KeyEvent.ACTION_DOWN) pick.accept(button);
            return true;
        }, event -> {
            if ((!fromGamepad(event.getSource()) && !fromGamepad(deviceSources(event.getDevice())))
                    || event.getAction() != MotionEvent.ACTION_MOVE) return false;
            final String button = motionButton(event);
            if (button != null) pick.accept(button);
            return true;
        });
        sheet.action(Lang.t(R.string.common_cancel), null, false, false, null);
        sheet.action(Lang.t(R.string.pad_unassigned), null, false, true, () -> assign(in[0], null));
        sheet.onDismiss(this::show);
        sheet.show();
    }

    /**
     * Gives PS4 button `input` the gamepad button `button` (null: none). Another PS4 button that had it gets this one's old
     * button(s) in its place, so no gamepad button is lost. A button the PS4 button already has changes nothing.
     */
    private void assign(String input, String button) {
        final Map<String, List<String>> map = load();
        final List<String> old = map.get(input);
        if (button != null && old.contains(button)) return;
        if (button != null) {
            for (Map.Entry<String, List<String>> e : map.entrySet()) {
                if (e.getKey().equals(input) || !e.getValue().contains(button)) continue;
                final List<String> swapped = new ArrayList<>();
                for (String b : e.getValue()) {
                    for (String put : b.equals(button) ? old : Arrays.asList(b)) {
                        if (!put.equals(button) && !swapped.contains(put) && swapped.size() < MAX_BIND) swapped.add(put);
                    }
                }
                e.setValue(swapped);
            }
        }
        map.put(input, button != null ? new ArrayList<>(Arrays.asList(button)) : new ArrayList<>());
        write(map);
    }

    private void write(Map<String, List<String>> map) {
        try {
            save(map);
            edited = true;
        } catch (IOException e) {
            Toast.makeText(a, Lang.t(R.string.pad_save_failed, AppFiles.configFile().getName(), e.getMessage()), Toast.LENGTH_LONG).show();
        }
        changed.run();
    }

    // --- basara.ini ---------------------------------------------------------------------------------------------

    private static List<String> defaults(String[] in) {
        return new ArrayList<>(Arrays.asList(in[2].split(",")));
    }

    private static Map<String, List<String>> defaultMap() {
        final Map<String, List<String>> map = new LinkedHashMap<>();
        for (String[] in : INPUTS) map.put(in[0], defaults(in));
        return map;
    }

    /** The key of a pad.<input>= line for one of INPUTS, else null. */
    private static String padInput(String line) {
        final int eq = line.indexOf('=');
        if (!line.startsWith("pad.") || eq < 0) return null;
        final String input = line.substring(4, eq);
        for (String[] in : INPUTS) {
            if (in[0].equals(input)) return input;
        }
        return null;
    }

    /** Every PS4 button's gamepad buttons now: the defaults, and the file's pad.* lines over them (the last one wins). */
    static Map<String, List<String>> load() {
        final Map<String, List<String>> map = defaultMap();
        final String text = AppFiles.readText(AppFiles.configFile());
        if (text == null) return map;
        for (String line : text.split("\n")) {
            final String input = padInput(line);
            if (input == null) continue;
            final List<String> buttons = new ArrayList<>();
            for (String name : line.substring(line.indexOf('=') + 1).split(",")) {
                final String n = name.trim().toLowerCase(Locale.ROOT);
                if (!n.isEmpty() && buttons.size() < MAX_BIND) buttons.add(n);
            }
            map.put(input, buttons);
        }
        return map;
    }

    /**
     * The file again: its own lines but the pad.* ones for INPUTS, then one line for each PS4 button not at its default.
     * Created only when there is a line to write; when only comments and empty lines would be left, it is removed.
     */
    private static void save(Map<String, List<String>> map) throws IOException {
        final File file = AppFiles.configFile();
        final String text = AppFiles.readText(file);
        final StringBuilder out = new StringBuilder();
        boolean meaningful = false;
        if (text != null) {
            for (String line : text.split("\n", -1)) {
                if (padInput(line) != null) continue;
                final String t = line.trim();
                if (!t.isEmpty() && !t.startsWith("#")) meaningful = true;
                out.append(line).append('\n');
            }
            while (out.length() > 0 && out.charAt(out.length() - 1) == '\n' && (out.length() == 1 || out.charAt(out.length() - 2) == '\n')) {
                out.setLength(out.length() - 1); // no growing tail of empty lines
            }
        } else {
            out.append(HEADER).append('\n');
        }
        boolean any = false;
        for (String[] in : INPUTS) {
            final List<String> buttons = map.get(in[0]);
            if (buttons.equals(defaults(in))) continue;
            out.append("pad.").append(in[0]).append('=').append(String.join(",", buttons)).append('\n');
            any = true;
        }
        if (!any && !meaningful) {
            if (file.exists() && !file.delete()) throw new IOException(Lang.t(R.string.pad_error_delete, file));
            return;
        }
        final File dir = file.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException(Lang.t(R.string.pad_error_create, dir));
        final File tmp = new File(file.getPath() + ".tmp");
        AppFiles.writeText(tmp, out.toString());
        if (!tmp.renameTo(file)) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            throw new IOException(Lang.t(R.string.pad_error_write, file));
        }
    }

    // --- gamepad buttons ---------------------------------------------------------------------------------------

    /** Cheap USB pads are joysticks whose key events arrive with the keyboard source (as SDLActivity notes). */
    private static int deviceSources(InputDevice device) {
        return device == null ? 0 : device.getSources();
    }

    private static boolean fromGamepad(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    /** Android's gamepad key codes by SDL's names (SDL's Android joystick code maps them the same way). */
    private static String keyButton(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A: return "a";
            case KeyEvent.KEYCODE_BUTTON_B: return "b";
            case KeyEvent.KEYCODE_BUTTON_X: return "x";
            case KeyEvent.KEYCODE_BUTTON_Y: return "y";
            case KeyEvent.KEYCODE_BUTTON_L1: return "leftshoulder";
            case KeyEvent.KEYCODE_BUTTON_R1: return "rightshoulder";
            case KeyEvent.KEYCODE_BUTTON_L2: return "lefttrigger";
            case KeyEvent.KEYCODE_BUTTON_R2: return "righttrigger";
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return "leftstick";
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return "rightstick";
            case KeyEvent.KEYCODE_BUTTON_START:
            case KeyEvent.KEYCODE_MENU: return "start";
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_BACK: return "back";
            case KeyEvent.KEYCODE_BUTTON_MODE: return "guide";
            case KeyEvent.KEYCODE_DPAD_UP: return "dpup";
            case KeyEvent.KEYCODE_DPAD_DOWN: return "dpdown";
            case KeyEvent.KEYCODE_DPAD_LEFT: return "dpleft";
            case KeyEvent.KEYCODE_DPAD_RIGHT: return "dpright";
            // B4S, 2026-12-10 (agent GAMEPAD, docs/research/gamepad-otg-2026-12-10.md): a generic USB pad's numbered buttons,
            // by the names the runtime's mapping gives them (runtime/pcport/pad_automap.h: the PS-style generic layout).
            case KeyEvent.KEYCODE_BUTTON_1: return "y";
            case KeyEvent.KEYCODE_BUTTON_2: return "b";
            case KeyEvent.KEYCODE_BUTTON_3: return "a";
            case KeyEvent.KEYCODE_BUTTON_4: return "x";
            case KeyEvent.KEYCODE_BUTTON_5: return "leftshoulder";
            case KeyEvent.KEYCODE_BUTTON_6: return "rightshoulder";
            case KeyEvent.KEYCODE_BUTTON_7: return "lefttrigger";
            case KeyEvent.KEYCODE_BUTTON_8: return "righttrigger";
            case KeyEvent.KEYCODE_BUTTON_9: return "back";
            case KeyEvent.KEYCODE_BUTTON_10: return "start";
            case KeyEvent.KEYCODE_BUTTON_11: return "leftstick";
            case KeyEvent.KEYCODE_BUTTON_12: return "rightstick";
            case KeyEvent.KEYCODE_BUTTON_13: return "guide";
            case KeyEvent.KEYCODE_BUTTON_14: return "paddle1";
            case KeyEvent.KEYCODE_BUTTON_15: return "paddle2";
            case KeyEvent.KEYCODE_BUTTON_16: return "paddle3";
            default: return null;
        }
    }

    /**
     * B4S, 2026-12-10 (agent GAMEPAD): a generic USB pad's numbered key as the standard key in its place (the same layout,
     * runtime/pcport/pad_automap.h), for the in-game menu and its sheets (PauseMenu, Sheet.inGame): 3 (×) presses as A,
     * 2 (○) goes back as B, 11 and 12 are L3 and R3. Every other key as it is.
     */
    static int standardKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_1: return KeyEvent.KEYCODE_BUTTON_Y;
            case KeyEvent.KEYCODE_BUTTON_2: return KeyEvent.KEYCODE_BUTTON_B;
            case KeyEvent.KEYCODE_BUTTON_3: return KeyEvent.KEYCODE_BUTTON_A;
            case KeyEvent.KEYCODE_BUTTON_4: return KeyEvent.KEYCODE_BUTTON_X;
            case KeyEvent.KEYCODE_BUTTON_11: return KeyEvent.KEYCODE_BUTTON_THUMBL;
            case KeyEvent.KEYCODE_BUTTON_12: return KeyEvent.KEYCODE_BUTTON_THUMBR;
            default: return keyCode;
        }
    }

    /** Triggers that only report as an axis, and a D-pad that reports as a hat. */
    private static String motionButton(MotionEvent event) {
        if (Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE)) > 0.6f) {
            return "lefttrigger";
        }
        if (Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS)) > 0.6f) {
            return "righttrigger";
        }
        final float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X), hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (hatY < -0.5f) return "dpup";
        if (hatY > 0.5f) return "dpdown";
        if (hatX < -0.5f) return "dpleft";
        if (hatX > 0.5f) return "dpright";
        return null;
    }

    /** A PS4 button's name in the list (INPUTS; L3, R3 and the D-pad in the launcher's language). */
    private static String label(String[] in) {
        if (in[1] != null) return in[1];
        switch (in[0]) {
            case "l3": return name("leftstick");
            case "r3": return name("rightstick");
            case "up": return name("dpup");
            case "down": return name("dpdown");
            case "left": return name("dpleft");
            default: return name("dpright");
        }
    }

    /** The gamepad buttons as a player reads them; none: "Tidak dipasang". */
    private static String names(List<String> buttons) {
        if (buttons.isEmpty()) return Lang.t(R.string.pad_unassigned);
        String s = null;
        for (String b : buttons) s = s == null ? name(b) : Lang.t(R.string.pad_names_or, s, name(b));
        return s;
    }

    private static String name(String button) {
        switch (button) {
            case "a": return Lang.t(R.string.pad_button_a);
            case "b": return Lang.t(R.string.pad_button_b);
            case "x": return Lang.t(R.string.pad_button_x);
            case "y": return Lang.t(R.string.pad_button_y);
            case "leftshoulder": return "LB / L1";
            case "rightshoulder": return "RB / R1";
            case "lefttrigger": return "LT / L2";
            case "righttrigger": return "RT / R2";
            case "leftstick": return Lang.t(R.string.pad_button_l3);
            case "rightstick": return Lang.t(R.string.pad_button_r3);
            case "start": return "Start / Options";
            case "back": return "Back / Select";
            case "guide": return "Home / Guide";
            case "touchpad": return "Touchpad (DualShock 4 / DualSense)";
            case "dpup": return Lang.t(R.string.pad_button_dpad_up);
            case "dpdown": return Lang.t(R.string.pad_button_dpad_down);
            case "dpleft": return Lang.t(R.string.pad_button_dpad_left);
            case "dpright": return Lang.t(R.string.pad_button_dpad_right);
            default: return button; // a name from a hand-written line (misc1, paddle1, ...)
        }
    }
}
