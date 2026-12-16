package dev.nxnative.android;

import android.app.Activity;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;

/** The launcher exits this process when its native thread ends. */
public final class Arm32StartActivity extends Activity
        implements SurfaceHolder.Callback, InputManager.InputDeviceListener {
    private static final int[] AXES = {
        MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ,
        MotionEvent.AXIS_RX, MotionEvent.AXIS_RY, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y,
        MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, MotionEvent.AXIS_BRAKE
    };

    private final HashSet<Integer> pads = new HashSet<>();
    private final HashMap<Integer, int[]> deviceAxes = new HashMap<>();
    private final float[] axisValues = new float[AXES.length];
    private InputManager inputManager;
    private boolean started, windowAttached, notedKey, notedAxes;
    // The controller applet's Players window (CtrlScreen's, which needs a GameActivity): the game's thread waits on it, so without it a game that
    // asks for players (Pikmin 3 Deluxe's Bingo Battle: 2 to 2) waited for good with nothing on the screen
    private final Handler ui = new Handler(Looper.getMainLooper());
    private FrameLayout content;
    private dev.peanuts.controllers.JoinScreen join;
    private dev.peanuts.controllers.JoinState joinState;   // what the window shows
    private final Runnable joinTick = new Runnable() {
        @Override public void run() {
            if (!started || isFinishing() || isDestroyed()) return;
            byte[] b = Native.ctrlState();
            String raw = b == null ? "closed" : new String(b, StandardCharsets.UTF_8);
            dev.peanuts.controllers.JoinState s = raw.startsWith("open") ? dev.peanuts.controllers.JoinState.parse(raw) : null;
            if (s != null) {
                if (join == null) {
                    join = new dev.peanuts.controllers.JoinScreen(Arm32StartActivity.this, null, new dev.peanuts.controllers.JoinScreen.Actions() {
                        @Override public void cancel() { Native.ctrlButton(0); }
                        @Override public void ok() { Native.ctrlButton(1); }
                        @Override public void touch() {}
                    });
                    content.addView(join, new FrameLayout.LayoutParams(-1, -1));
                    Native.note("ARM32: the controller applet's Players window shows");
                }
                joinState = s;
                join.update(s, raw, false);
            } else if (join != null) {
                content.removeView(join);
                join = null;
                joinState = null;
            }
            ui.postDelayed(this, join != null ? 100 : 250);
        }
    };

    @SuppressWarnings("deprecation") // Set edge-to-edge explicitly on Android 12–14.
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (!BuildConfig.NX_ARM32_PREPARED) { finish(); return; }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setDecorFitsSystemWindows(false);
        content = new FrameLayout(this);
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        surface.setFocusableInTouchMode(true);
        content.addView(surface, new FrameLayout.LayoutParams(-1, -1));
        surface.requestFocus();
        TextView status = new TextView(this);
        status.setText("Verifying ARM32 startup…");
        content.addView(status, new FrameLayout.LayoutParams(-1, -2));
        setContentView(content);
        long title = getIntent().getLongExtra("title", 0), version = getIntent().getLongExtra("version", -1);
        new Thread(() -> {
            try {
                File exit = new File(getFilesDir(), "arm32-exit");
                Files.write(exit.toPath(), new byte[0]);
                // Match GameActivity's per-title choice before PN can initialize Vulkan.
                String titleId = String.format(Locale.ROOT, "%016X", title);
                ArrayList<String> driver = new ArrayList<>();
                GpuDriver.env(this, titleId, driver);
                String padMap = Prefs.padMap(this, titleId);
                if (padMap.isEmpty() && !Prefs.ownPadMap(this, titleId)) padMap = Prefs.PEANUTS_PAD_MAP;
                if (!padMap.isEmpty()) driver.add("DM_PAD_MAP=" + padMap);
                Arm32Workflow.start(this, title, version, new File(getFilesDir(), "arm32-start.log"),
                                    exit, BuildConfig.VERSION_NAME, getIntent().getByteArrayExtra("checked"), driver);
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    started = true;
                    attachSurface(surface.getHolder());
                    if (Native.hasInput()) {
                        inputManager = getSystemService(InputManager.class);
                        inputManager.registerInputDeviceListener(this, null);
                    }
                    status.setVisibility(View.GONE);
                    ui.post(joinTick);
                });
            } catch (IOException | RuntimeException | UnsatisfiedLinkError e) {
                runOnUiThread(() -> status.setText(e.toString()));
            }
        }, "arm32-entry").start();
    }

    private void attachSurface(SurfaceHolder holder) {
        if (started && holder.getSurface().isValid()) {
            Native.setSurface(holder.getSurface());
            windowAttached = true;
        }
    }

    @Override public void surfaceCreated(SurfaceHolder holder) { attachSurface(holder); }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) { attachSurface(holder); }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { detachSurface(); }

    private void detachSurface() {
        if (windowAttached) {
            Native.setSurface(null);
            windowAttached = false;
        }
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && BuildConfig.NX_ARM32_PREPARED) {
            WindowInsetsController bars = getWindow().getInsetsController();
            if (bars != null) {
                bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                bars.hide(WindowInsets.Type.systemBars());
            }
        } else releasePads();
    }

    @Override protected void onPause() {
        releasePads();
        super.onPause();
    }

    @Override protected void onDestroy() {
        ui.removeCallbacks(joinTick);
        if (inputManager != null) inputManager.unregisterInputDeviceListener(this);
        releasePads();
        detachSurface();
        started = false;
        super.onDestroy();
    }

    /** Back cancels the Players window while it shows, as in GameActivity (CtrlScreen.back) */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (join != null) { Native.ctrlButton(0); return; }
        super.onBackPressed();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int action = event.getAction();
        int code = event.getKeyCode();
        // B cancels the Players window while nobody has joined: the host takes B only from player 1's controller
        // (pad_join_key), and the window's own Cancel needs the touchscreen
        if (join != null && code == KeyEvent.KEYCODE_BUTTON_B && action == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0
                && joinState != null && joinState.slots.stream().noneMatch(dev.peanuts.controllers.JoinState.Slot::joined)) {
            Native.ctrlButton(0);
            Native.note("ARM32: B cancels the Players window (nobody joined)");
            return true;
        }
        if (inputManager != null && hasWindowFocus()
                && (event.isFromSource(InputDevice.SOURCE_GAMEPAD) || event.isFromSource(InputDevice.SOURCE_DPAD)
                    || event.isFromSource(InputDevice.SOURCE_JOYSTICK))
                && (action == KeyEvent.ACTION_DOWN || action == KeyEvent.ACTION_UP)
                && (KeyEvent.isGamepadButton(code) || code >= KeyEvent.KEYCODE_DPAD_UP && code <= KeyEvent.KEYCODE_DPAD_CENTER)) {
            InputDevice device = event.getDevice();
            boolean down = action == KeyEvent.ACTION_DOWN;
            if (device != null && !device.isVirtual()
                    && (pads.contains(device.getId()) || down && addPad(device))
                    && Native.key(device.getId(), code, down)) {
                if (down && !notedKey) {
                    notedKey = true;
                    Native.note("ARM32 input: first physical gamepad button accepted");
                }
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        if (inputManager == null || !hasWindowFocus() || !event.isFromSource(InputDevice.SOURCE_JOYSTICK)
                || event.getActionMasked() != MotionEvent.ACTION_MOVE) return super.onGenericMotionEvent(event);
        InputDevice device = event.getDevice();
        if (device == null || device.isVirtual()) return super.onGenericMotionEvent(event);
        int id = device.getId();
        int[] axes = deviceAxes.computeIfAbsent(id, unused -> {
            int[] present = new int[AXES.length];
            int count = 0;
            for (int axis : AXES) if (device.getMotionRange(axis, event.getSource()) != null) present[count++] = axis;
            return Arrays.copyOf(present, count);
        });
        for (int i = 0; i < axes.length; i++) axisValues[i] = event.getAxisValue(axes[i]);
        boolean moved = PadOrder.wakes(axisValues, axes.length);
        if ((pads.contains(id) || moved && addPad(device)) && Native.axes(id, axes, axisValues)) {
            if (moved && !notedAxes) {
                notedAxes = true;
                Native.note("ARM32 input: first physical joystick movement accepted");
            }
            return true;
        }
        return super.onGenericMotionEvent(event);
    }

    private boolean addPad(InputDevice device) {
        int id = device.getId();
        if (Native.deviceAdded(id, device.getName(), false) < 0 || !pads.add(id)) return false;
        dev.peanuts.controllers.PadSetup s = dev.peanuts.controllers.PadPrefs.get(this, device);
        Native.deviceSetup(id, s.map, s.dzLeft, s.dzRight, s.rangeLeft, s.rangeRight);
        return true;
    }

    private void releasePads() {
        for (int id : pads) Native.deviceRemoved(id);
        pads.clear();
    }

    @Override public void onInputDeviceAdded(int id) {}
    @Override public void onInputDeviceChanged(int id) { deviceAxes.remove(id); }
    @Override public void onInputDeviceRemoved(int id) {
        deviceAxes.remove(id);
        if (pads.remove(id)) Native.deviceRemoved(id);
    }
}
