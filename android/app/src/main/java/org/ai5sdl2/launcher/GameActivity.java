// AI5 launcher for Android: the game screen (SDL + the ai5-sdl2 engine).
// SPDX-License-Identifier: GPL-2.0-or-later
package org.ai5sdl2.launcher;

import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import org.libsdl.app.SDLActivity;
import org.ai5sdl2.launcher.AppSettings.BtnCfg;

import java.util.ArrayList;
import java.util.HashMap;

public class GameActivity extends SDLActivity {
    public static final String EXTRA_PATH = "path";
    public static final String EXTRA_ARGS = "args";
    // the game executable chosen in the launcher (the engine reads AI5_EXE)
    public static final String EXTRA_EXE = "exe";
    public static final String EXTRA_GAME = "game";
    private static final int REQ_IMAGE = 10;

    private FrameLayout overlay;

    private ButtonLayer layer;

    private String gameId() {
        String g = getIntent().getStringExtra(EXTRA_GAME);
        return g != null ? g : "default";
    }

    private SharedPreferences prefs() {
        return AppSettings.prefs(this);
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL2", "SDL2_ttf", "SDL2_mixer", "main" };
    }

    @Override
    protected String[] getArguments() {
        AppSettings.portrait = isPortrait();
        // fonts are copied to <files>/fonts by the launcher
        nativeSetenv("AI5_DATA_DIR", getFilesDir().getAbsolutePath());
        nativeSetenv("SDL_ANDROID_TRAP_BACK_BUTTON", "1");
        // saves go to <game folder>/launcher-save, apart from the PC saves
        nativeSetenv("AI5_SAVE_DIR", "launcher-save");
        String exe = getIntent().getStringExtra(EXTRA_EXE);
        nativeSetenv("AI5_EXE", exe != null ? exe : "");
        applyPadSettings();
        applyDisplaySettings();
        ArrayList<String> args = new ArrayList<>();
        String[] extra = getIntent().getStringArrayExtra(EXTRA_ARGS);
        if (extra != null) {
            for (String a : extra)
                args.add(a);
        }
        args.add(getIntent().getStringExtra(EXTRA_PATH));
        return args.toArray(new String[0]);
    }

    // the engine reads these every frame, so changes apply at once
    private void applyDisplaySettings() {
        nativeSetenv("AI5_STRETCH", AppSettings.stretch(this, gameId()) ? "1" : "0");
        nativeSetenv("AI5_BACKGROUND", AppSettings.backgroundEnv(this, gameId()));
        nativeSetenv("AI5_OPEN_ALL", AppSettings.openAll(this, gameId()) ? "1" : "0");
        updateNotice();
    }

    private boolean isPortrait() {
        return getResources().getConfiguration().orientation == Configuration.ORIENTATION_PORTRAIT;
    }

    // held upright: the engine always shows the picture in its own ratio at the
    // top (the buttons go under it), so "꽉 채우기" is not possible; say so
    private TextView notice;

    private void updateNotice() {
        if (notice == null)
            return;
        boolean show = AppSettings.portrait && AppSettings.stretch(this, gameId());
        notice.setVisibility(show ? View.VISIBLE : View.GONE);
    }

    @Override
    public void onConfigurationChanged(Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        boolean p = newConfig.orientation == Configuration.ORIENTATION_PORTRAIT;
        if (p != AppSettings.portrait) {
            AppSettings.portrait = p;
            applyPadSettings(); // the gamepad mapping of this way of holding the phone
            if (layer != null)
                layer.onOrientationChanged();
            updateNotice();
        }
    }

    private void applyPadSettings() {
        nativeSetenv("AI5_CONTROLLER", AppSettings.controllerConfig(this, gameId()));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // use the whole screen, including the area around a camera cutout
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        hideSystemBars();
        if (mLayout != null) {
            addControls();
            // CI screenshot of the button editor
            if (getIntent().getBooleanExtra("debug_edit", false))
                overlay.postDelayed(() -> { layer.startEditing(); layer.select("skip"); }, 3000);
        }
    }

    // full screen: hide the status and navigation bars (swipe to show them)
    @SuppressWarnings("deprecation")
    private void hideSystemBars() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            hideSystemBars();
            // dialogs (settings, button list) took the focus: redraw the buttons
            if (layer != null && overlay != null)
                overlay.postDelayed(layer::refresh, 150);
        }
    }

    // ------------------------------------------------------------ buttons

    private void addControls() {
        overlay = new FrameLayout(this);
        mLayout.addView(overlay, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        layer = new ButtonLayer(this, overlay, gameId(), new ButtonLayer.Host() {
            @Override public void keyDown(int k) { onNativeKeyDown(k); }
            @Override public void keyUp(int k) { onNativeKeyUp(k); }
            @Override public void onGear() { showSettings(); }
            @Override public void onEditEnd() {}
        });
        notice = new TextView(this);
        notice.setText("(세로화면에서는 원본비율로 출력됩니다.)");
        notice.setTextColor(0xCCFFFFFF);
        notice.setTextSize(12);
        notice.setPadding(dp(10), dp(3), dp(10), dp(3));
        GradientDrawable nbg = new GradientDrawable();
        nbg.setColor(0x66000000);
        nbg.setCornerRadius(dp(10));
        notice.setBackground(nbg);
        FrameLayout.LayoutParams nlp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        nlp.bottomMargin = dp(6);
        overlay.addView(notice, nlp);
        updateNotice();
    }

    private int dp(float v) {
        return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                getResources().getDisplayMetrics());
    }

    // ------------------------------------------------------------ settings (⚙)

    private void showSettings() {
        boolean oa = AppSettings.openAll(this, gameId());
        boolean hasOa = AppSettings.supportsOpenAll(gameId());
        String[] items = {
            "🖥  화면 설정",
            "🔘  가상 버튼 (위치·크기·투명도·표시할 버튼)",
            "🎮  키맵핑 (게임패드)",
            hasOa ? "🔓  회상·감상 처음부터 열기: " + (oa ? "켜짐" : "꺼짐") + "  (누르면 바꾸기)"
                  : "🔓  회상·감상 처음부터 열기: 이 게임은 아직 지원 안 함",
            "⏻  게임 끝내기",
        };
        new AlertDialog.Builder(this)
                .setTitle("설정")
                .setItems(items, (d, which) -> {
                    switch (which) {
                    case 0: screenSettings(); break;
                    case 1: layer.startEditing(); break;
                    case 2: AppSettings.padSettings(this, gameId(), this::applyPadSettings); break;
                    case 3:
                        if (hasOa) {
                            AppSettings.setOpenAll(this, gameId(), !oa);
                            applyDisplaySettings();
                        }
                        showSettings();
                        break;
                    case 4:
                        new AlertDialog.Builder(this)
                                .setMessage("게임을 끝낼까요? 저장하지 않은 진행은 사라집니다.")
                                .setPositiveButton("끝내기", (d2, w) -> quitGame())
                                .setNegativeButton("취소", null)
                                .show();
                        break;
                    }
                })
                .setNegativeButton("닫기", null)
                .show();
    }

    private void screenSettings() {
        boolean stretch = AppSettings.stretch(this, gameId());
        boolean hasBg = !AppSettings.backgroundPath(this, gameId()).isEmpty();
        String[] items = {
            "화면 비율:  " + (stretch ? "꽉 채우기  (누르면 → 원본 비율)" : "원본 비율  (누르면 → 꽉 채우기)"),
            hasBg ? "배경화면 바꾸기 (원본 비율일 때 양옆에 보임)" : "배경화면 고르기 (원본 비율일 때 양옆에 보임)",
            hasBg ? "배경화면 없애기" : "배경화면 없애기  (지금 없음)",
        };
        new AlertDialog.Builder(this)
                .setTitle("화면 설정 — 바로 적용")
                .setItems(items, (d, which) -> {
                    switch (which) {
                    case 0:
                        AppSettings.setStretch(this, gameId(), !stretch);
                        applyDisplaySettings();
                        screenSettings();
                        break;
                    case 1:
                        pickBackground();
                        break;
                    case 2:
                        AppSettings.clearBackground(this, gameId());
                        applyDisplaySettings();
                        screenSettings();
                        break;
                    }
                })
                .setNegativeButton("닫기", null)
                .show();
    }

    private void pickBackground() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("image/*");
        try {
            startActivityForResult(i, REQ_IMAGE);
        } catch (Exception e) {
            // no picker available
        }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_IMAGE && res == RESULT_OK && data != null && data.getData() != null) {
            if (AppSettings.saveBackground(this, gameId(), data.getData()))
                applyDisplaySettings(); // the value carries the file time: the engine reloads it
        }
    }

    private void quitGame() {
        finish();
        // the engine runs in its own process (":game")
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    private boolean backLongDone;

    @Override
    public void onBackPressed() {
        if (layer != null && layer.editing) {
            layer.cancelEditing();
            return;
        }
        // back = the game's menu button (ESC, or a right / middle click)
        if (layer != null) {
            layer.backAction();
            return;
        }
        onNativeKeyDown(KeyEvent.KEYCODE_ESCAPE);
        onNativeKeyUp(KeyEvent.KEYCODE_ESCAPE);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            // holding the back key always opens the launcher settings (even if
            // ⚙ is hidden and the back key is mapped to something else)
            if (event.getAction() == KeyEvent.ACTION_DOWN) {
                if (event.getRepeatCount() == 0)
                    backLongDone = false;
                else if (!backLongDone && event.getRepeatCount() >= 3) {
                    backLongDone = true;
                    runOnUiThread(this::showSettings);
                }
            } else if (event.getAction() == KeyEvent.ACTION_UP) {
                if (!backLongDone)
                    onBackPressed();
                backLongDone = false;
            }
            return true;
        }
        // a gamepad button mapped to "런처 설정 열기 (⚙)" opens the settings
        // like the on-screen ⚙ button (the engine knows no such action)
        if ((event.getSource() & (android.view.InputDevice.SOURCE_GAMEPAD
                | android.view.InputDevice.SOURCE_JOYSTICK)) != 0
                && AppSettings.padKeyIsGear(this, gameId(), event.getKeyCode())) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
                runOnUiThread(this::showSettings);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    protected void onPause() {
        if (layer != null) {
            if (layer.ctrlHeld)
                layer.setSkip(false);
            layer.setStickKeys(false, false, false, false);
        }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        // make sure the engine process does not linger
        android.os.Process.killProcess(android.os.Process.myPid());
    }
}
