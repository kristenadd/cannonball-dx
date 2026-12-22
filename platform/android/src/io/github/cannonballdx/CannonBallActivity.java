package io.github.cannonballdx;

import android.content.res.AssetManager;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * CannonBall DX on Android. Turns the intent's extras into command-line options, unpacks res/, and lets
 * only a real keyboard's keys through to the game (the cabinet's controls are read in src/main/android).
 */
public class CannonBallActivity extends SDLActivity {
    private static final String TAG = "CannonBall";

    @Override
    protected void onCreate(Bundle state) {
        try {
            unpackResources();
        } catch (IOException e) {
            Log.e(TAG, "Cannot unpack the game's resources", e);
        }
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    /** Leaving the game ends it: nothing stays in memory, and the next launch reads its own options. */
    @Override
    protected void onStop() {
        super.onStop();
        finish();
    }

    /** The game keeps its state in globals, so every launch needs a new process. */
    @Override
    protected void onDestroy() {
        Process.killProcess(Process.myPid());
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "main" };
    }

    // ---- Launch options ----

    /** An option left out of the intent gets its default, whatever an earlier launch chose. */
    @Override
    protected String[] getArguments() {
        String[] arguments = {
            "-difficulty", extra("difficulty", "normal"),
            "-freeplay", extra("free_play", "1"),
            "-timer", extra("timer", "1"),
            "-transmission", extra("transmission", "manual"),
        };
        Log.i(TAG, "Options: " + android.text.TextUtils.join(" ", arguments));
        return arguments;
    }

    /** An extra of any type (am start's --es, --ei and --ez all work) as a string. */
    private String extra(String name, String byDefault) {
        Bundle extras = getIntent() != null ? getIntent().getExtras() : null;
        Object value = extras != null ? extras.get(name) : null;
        return value != null && !value.toString().isEmpty() ? value.toString() : byDefault;
    }

    // ---- Input: a keyboard only ----

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_VOLUME_UP:
            case KeyEvent.KEYCODE_VOLUME_DOWN:
            case KeyEvent.KEYCODE_VOLUME_MUTE:
                return super.dispatchKeyEvent(event);   // Android's, from any device
        }
        // Straight to SDL's keyboard: its own handler takes a keyboard's arrow keys for a gamepad's D-pad.
        if (isKeyboard(event)) {
            if (event.getAction() == KeyEvent.ACTION_DOWN)
                onNativeKeyDown(event.getKeyCode());
            else if (event.getAction() == KeyEvent.ACTION_UP)
                onNativeKeyUp(event.getKeyCode());
        }
        return true;
    }

    /**
     * The cabinet's "robot" and "umidokey2" devices send its wheel as Left/Right, its shifter as Up/Down and its
     * pedals as gamepad A/B. Those, gamepads and remotes are not alphabetic keyboards.
     */
    private static boolean isKeyboard(KeyEvent event) {
        InputDevice device = event.getDevice();
        return device != null
            && device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC
            && !KeyEvent.isGamepadButton(event.getKeyCode());
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        return true;
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        return true;
    }

    // ---- Files ----

    /** Copy res/ from the APK to the app's folder, once for each installed build. Other files there are kept. */
    private void unpackResources() throws IOException {
        File folder = getExternalFilesDir(null);
        if (folder == null)
            throw new IOException("no external storage");
        String build = String.valueOf(new File(getPackageCodePath()).lastModified());
        File stamp = new File(folder, "res/.build");
        if (build.equals(read(stamp)))
            return;
        for (String name : new String[] { "res", "roms" })
            copyAssets(getAssets(), name, new File(folder, name));
        try (OutputStream out = new FileOutputStream(stamp)) {
            out.write(build.getBytes("UTF-8"));
        }
    }

    private static void copyAssets(AssetManager assets, String from, File to) throws IOException {
        if (!to.isDirectory() && !to.mkdirs())
            throw new IOException("cannot create " + to);
        for (String name : assets.list(from)) {
            try (InputStream in = assets.open(from + "/" + name);
                 OutputStream out = new FileOutputStream(new File(to, name))) {
                byte[] buffer = new byte[65536];
                for (int count; (count = in.read(buffer)) > 0; )
                    out.write(buffer, 0, count);
            }
        }
    }

    private static String read(File file) {
        try (InputStream in = new FileInputStream(file)) {
            byte[] buffer = new byte[64];
            int count = in.read(buffer);
            return count > 0 ? new String(buffer, 0, count, "UTF-8") : "";
        } catch (IOException e) {
            return "";
        }
    }
}
