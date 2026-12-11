#include "safearea.h"
#include <dmsdk/sdk.h>

#ifdef DM_PLATFORM_ANDROID
#include "safearea_jni.h"

namespace safeareans
{

    // Activity.isInMultiWindowMode()
    static const int API_LEVEL_MULTI_WINDOW = 24;
    // WindowInsets.getDisplayCutout()
    static const int API_LEVEL_DISPLAY_CUTOUT = 28;
    // WindowInsets.getInsets(int) and WindowInsets.Type
    static const int API_LEVEL_INSETS_TYPES = 30;
    // WindowInsets.getRoundedCorner(int)
    static const int API_LEVEL_ROUNDED_CORNERS = 31;

    // Every JNI call below creates local references. Lua runs on the native thread, which never
    // returns to Java, so they would pile up on every call unless released with a local frame.
    static const jint LOCAL_FRAME_CAPACITY = 32;

    static const jint POSITION_TOP_LEFT = 0;
    static const jint POSITION_TOP_RIGHT = 1;
    static const jint POSITION_BOTTOM_RIGHT = 2;
    static const jint POSITION_BOTTOM_LEFT = 3;

    struct SideInsets
    {
        int left, top, right, bottom;
    };

    static const SideInsets ZERO_INSETS = {0, 0, 0, 0};

    static bool ClearPendingException(JNIEnv *env)
    {
        bool has_exception = env->ExceptionCheck();
        if (has_exception)
        {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        return has_exception;
    }

    static int MaxInt(int first, int second)
    {
        return first > second ? first : second;
    }

    static SideInsets CombineInsets(const SideInsets &first, const SideInsets &second)
    {
        SideInsets combined;
        combined.left = MaxInt(first.left, second.left);
        combined.top = MaxInt(first.top, second.top);
        combined.right = MaxInt(first.right, second.right);
        combined.bottom = MaxInt(first.bottom, second.bottom);
        return combined;
    }

    static void WriteInsets(const SideInsets &side_insets, Insets *insets)
    {
        insets->left = (float)side_insets.left;
        insets->top = (float)side_insets.top;
        insets->right = (float)side_insets.right;
        insets->bottom = (float)side_insets.bottom;
    }

    static int CallIntGetter(JNIEnv *env, jobject object, jclass object_class, const char *method_name)
    {
        jmethodID method = env->GetMethodID(object_class, method_name, "()I");
        return env->CallIntMethod(object, method);
    }

    static int GetIntFieldByName(JNIEnv *env, jobject object, jclass object_class, const char *field_name)
    {
        jfieldID field = env->GetFieldID(object_class, field_name, "I");
        return env->GetIntField(object, field);
    }

    static jobject GetActivity()
    {
        return dmGraphics::GetNativeAndroidActivity();
    }

    // Insets of the whole window. A NativeActivity renders into the window's own surface,
    // so these are exactly the parts of the game view that are covered.
    static jobject GetRootWindowInsets(JNIEnv *env)
    {
        jobject activity = GetActivity();
        jclass activity_class = env->FindClass("android/app/Activity");
        jmethodID get_window = env->GetMethodID(activity_class, "getWindow", "()Landroid/view/Window;");
        jobject window = env->CallObjectMethod(activity, get_window);
        jobject window_insets = NULL;
        if (window && !ClearPendingException(env))
        {
            jclass window_class = env->FindClass("android/view/Window");
            jmethodID get_decor_view = env->GetMethodID(window_class, "getDecorView", "()Landroid/view/View;");
            jobject decor_view = env->CallObjectMethod(window, get_decor_view);
            if (decor_view && !ClearPendingException(env))
            {
                jclass view_class = env->FindClass("android/view/View");
                jmethodID get_root_window_insets = env->GetMethodID(view_class, "getRootWindowInsets", "()Landroid/view/WindowInsets;");
                window_insets = env->CallObjectMethod(decor_view, get_root_window_insets);
            }
        }
        bool has_exception = ClearPendingException(env);
        return has_exception ? NULL : window_insets;
    }

    static bool IsInMultiWindowMode(JNIEnv *env, int api_level)
    {
        bool is_in_multi_window = false;
        if (api_level >= API_LEVEL_MULTI_WINDOW)
        {
            jobject activity = GetActivity();
            jclass activity_class = env->FindClass("android/app/Activity");
            jmethodID is_in_multi_window_mode = env->GetMethodID(activity_class, "isInMultiWindowMode", "()Z");
            jboolean result = env->CallBooleanMethod(activity, is_in_multi_window_mode);
            bool has_exception = ClearPendingException(env);
            is_in_multi_window = !has_exception && result == JNI_TRUE;
        }
        return is_in_multi_window;
    }

    // No cutout means the window doesn't overlap one (no notch, or the bottom half of a split screen).
    static SideInsets ReadCutoutInsets(JNIEnv *env, jobject window_insets)
    {
        SideInsets cutout_insets = ZERO_INSETS;
        jclass window_insets_class = env->FindClass("android/view/WindowInsets");
        jmethodID get_display_cutout = env->GetMethodID(window_insets_class, "getDisplayCutout", "()Landroid/view/DisplayCutout;");
        jobject cutout = env->CallObjectMethod(window_insets, get_display_cutout);
        if (cutout && !ClearPendingException(env))
        {
            jclass cutout_class = env->FindClass("android/view/DisplayCutout");
            cutout_insets.left = CallIntGetter(env, cutout, cutout_class, "getSafeInsetLeft");
            cutout_insets.top = CallIntGetter(env, cutout, cutout_class, "getSafeInsetTop");
            cutout_insets.right = CallIntGetter(env, cutout, cutout_class, "getSafeInsetRight");
            cutout_insets.bottom = CallIntGetter(env, cutout, cutout_class, "getSafeInsetBottom");
        }
        bool has_exception = ClearPendingException(env);
        return has_exception ? ZERO_INSETS : cutout_insets;
    }

    // API 30+: only the bars that are visible right now.
    static SideInsets ReadVisibleSystemBarInsets(JNIEnv *env, jobject window_insets)
    {
        SideInsets bar_insets = ZERO_INSETS;
        jclass type_class = env->FindClass("android/view/WindowInsets$Type");
        jmethodID system_bars = env->GetStaticMethodID(type_class, "systemBars", "()I");
        jint system_bars_type = env->CallStaticIntMethod(type_class, system_bars);
        jclass window_insets_class = env->FindClass("android/view/WindowInsets");
        jmethodID get_insets = env->GetMethodID(window_insets_class, "getInsets", "(I)Landroid/graphics/Insets;");
        jobject insets = env->CallObjectMethod(window_insets, get_insets, system_bars_type);
        if (insets && !ClearPendingException(env))
        {
            jclass insets_class = env->FindClass("android/graphics/Insets");
            bar_insets.left = GetIntFieldByName(env, insets, insets_class, "left");
            bar_insets.top = GetIntFieldByName(env, insets, insets_class, "top");
            bar_insets.right = GetIntFieldByName(env, insets, insets_class, "right");
            bar_insets.bottom = GetIntFieldByName(env, insets, insets_class, "bottom");
        }
        bool has_exception = ClearPendingException(env);
        return has_exception ? ZERO_INSETS : bar_insets;
    }

    // API 24-29. Only used in multi-window, where immersive mode is off and the bars are visible anyway.
    static SideInsets ReadLegacySystemWindowInsets(JNIEnv *env, jobject window_insets)
    {
        SideInsets bar_insets;
        jclass window_insets_class = env->FindClass("android/view/WindowInsets");
        bar_insets.left = CallIntGetter(env, window_insets, window_insets_class, "getSystemWindowInsetLeft");
        bar_insets.top = CallIntGetter(env, window_insets, window_insets_class, "getSystemWindowInsetTop");
        bar_insets.right = CallIntGetter(env, window_insets, window_insets_class, "getSystemWindowInsetRight");
        bar_insets.bottom = CallIntGetter(env, window_insets, window_insets_class, "getSystemWindowInsetBottom");
        bool has_exception = ClearPendingException(env);
        return has_exception ? ZERO_INSETS : bar_insets;
    }

    static SideInsets ReadSystemBarInsets(JNIEnv *env, jobject window_insets, int api_level)
    {
        SideInsets bar_insets;
        if (api_level >= API_LEVEL_INSETS_TYPES)
        {
            bar_insets = ReadVisibleSystemBarInsets(env, window_insets);
        }
        else
        {
            bar_insets = ReadLegacySystemWindowInsets(env, window_insets);
        }
        return bar_insets;
    }

    // Fullscreen keeps the old behaviour (cutout only), since immersive mode hides the bars.
    // In multi-window Android ignores immersive mode, so the visible bars are added too.
    static SafeAreaStatus ReadInsets(JNIEnv *env, int api_level, Insets *insets)
    {
        SafeAreaStatus status = STATUS_OK;
        jobject window_insets = GetRootWindowInsets(env);
        bool is_in_multi_window = IsInMultiWindowMode(env, api_level);
        bool has_cutout_api = api_level >= API_LEVEL_DISPLAY_CUTOUT;
        if (!window_insets)
        {
            status = STATUS_NOT_READY_YET;
        }
        else if (!has_cutout_api && !is_in_multi_window)
        {
            status = STATUS_NOT_AVAILABLE;
        }
        else
        {
            SideInsets cutout_insets = has_cutout_api ? ReadCutoutInsets(env, window_insets) : ZERO_INSETS;
            SideInsets bar_insets = is_in_multi_window ? ReadSystemBarInsets(env, window_insets, api_level) : ZERO_INSETS;
            SideInsets combined_insets = CombineInsets(cutout_insets, bar_insets);
            WriteInsets(combined_insets, insets);
        }
        return status;
    }

    static float ReadCornerRadius(JNIEnv *env, jobject window_insets, jmethodID get_rounded_corner, jmethodID get_radius, jint position)
    {
        float radius = 0.0f;
        jobject corner = env->CallObjectMethod(window_insets, get_rounded_corner, position);
        if (corner && !ClearPendingException(env))
        {
            radius = (float)env->CallIntMethod(corner, get_radius);
        }
        bool has_exception = ClearPendingException(env);
        return has_exception ? 0.0f : radius;
    }

    static SafeAreaStatus ReadCornersRadius(JNIEnv *env, Corners *corners)
    {
        SafeAreaStatus status = STATUS_OK;
        jobject window_insets = GetRootWindowInsets(env);
        if (!window_insets)
        {
            status = STATUS_NOT_READY_YET;
        }
        else
        {
            jclass window_insets_class = env->FindClass("android/view/WindowInsets");
            jmethodID get_rounded_corner = env->GetMethodID(window_insets_class, "getRoundedCorner", "(I)Landroid/view/RoundedCorner;");
            jclass rounded_corner_class = env->FindClass("android/view/RoundedCorner");
            jmethodID get_radius = env->GetMethodID(rounded_corner_class, "getRadius", "()I");
            corners->top_left = ReadCornerRadius(env, window_insets, get_rounded_corner, get_radius, POSITION_TOP_LEFT);
            corners->top_right = ReadCornerRadius(env, window_insets, get_rounded_corner, get_radius, POSITION_TOP_RIGHT);
            corners->bottom_right = ReadCornerRadius(env, window_insets, get_rounded_corner, get_radius, POSITION_BOTTOM_RIGHT);
            corners->bottom_left = ReadCornerRadius(env, window_insets, get_rounded_corner, get_radius, POSITION_BOTTOM_LEFT);
        }
        return status;
    }

    void ResizeGameView(float *bg_color)
    {
    }

    void SetBackgroundColor(float x, float y, float z, float w)
    {
    }

    SafeAreaStatus GetInsets(Insets *insets)
    {
        SafeAreaStatus status = STATUS_NOT_AVAILABLE;
        int api_level = android_get_device_api_level();
        if (api_level >= API_LEVEL_MULTI_WINDOW)
        {
            ThreadAttacher attacher;
            JNIEnv *env = attacher.env;
            if (env->PushLocalFrame(LOCAL_FRAME_CAPACITY) == JNI_OK)
            {
                status = ReadInsets(env, api_level, insets);
                env->PopLocalFrame(NULL);
            }
        }
        return status;
    }

    SafeAreaStatus GetCornersRadius(Corners *corners)
    {
        SafeAreaStatus status = STATUS_NOT_AVAILABLE;
        int api_level = android_get_device_api_level();
        if (api_level >= API_LEVEL_ROUNDED_CORNERS)
        {
            ThreadAttacher attacher;
            JNIEnv *env = attacher.env;
            if (env->PushLocalFrame(LOCAL_FRAME_CAPACITY) == JNI_OK)
            {
                status = ReadCornersRadius(env, corners);
                env->PopLocalFrame(NULL);
            }
        }
        return status;
    }

} // namespace
#endif // DM_PLATFORM_ANDROID
