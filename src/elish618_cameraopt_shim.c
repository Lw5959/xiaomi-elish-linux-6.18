/*
 * 小米平板 5 Pro (elish) 系统相机 (MiuiCamera) 机型门控兼容垫片
 *
 * 背景：HyperOS 4 移植包内置的 MiuiCamera.apk 来自新平板机型，不含 Elish 专属配置类，
 *       回退至通用配置类 Common 后会将静态字段 Bv.i.a 置为 Boolean.TRUE，导致 Camera.onResume
 *       跳过硬件开流并在 3 秒后以“当前相机版本和机型不匹配”退出。
 * 作用：包裹仅被系统相机加载的 /system_ext/lib64/libcameraopt_jni.so，在原库完成 JNI_OnLoad 注册后，
 *       保持全局 ro.product.device=elish 与原厂 APK 签名不变，先触发 Fe.c.I() 完成 Common 单例初始化，
 *       再将 Bv.i.a 设为 Boolean.FALSE，使系统相机走标准 Camera2 JPEG 拍照与预览管线。
 */
#include <dlfcn.h>
#include <jni.h>
#include <android/log.h>
#include <stddef.h>

#define LOG_TAG "elish618_camopt"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

#define ORIG_CAMOPT_PATH "/system/lib64/drm/libcameraopt_jni_orig.so"

static int clear_exc(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return 1;
    }
    return 0;
}

static jobject resolve_app_classloader(JNIEnv *env) {
    jclass at_cls = (*env)->FindClass(env, "android/app/ActivityThread");
    if (!at_cls || clear_exc(env)) return NULL;

    jobject app = NULL;
    jmethodID cur_app_mid = (*env)->GetStaticMethodID(
        env, at_cls, "currentApplication", "()Landroid/app/Application;");
    if (cur_app_mid && !clear_exc(env)) {
        app = (*env)->CallStaticObjectMethod(env, at_cls, cur_app_mid);
        if (clear_exc(env)) app = NULL;
    }

    if (app) {
        jclass ctx_cls = (*env)->FindClass(env, "android/content/Context");
        if (ctx_cls && !clear_exc(env)) {
            jmethodID get_cl = (*env)->GetMethodID(
                env, ctx_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
            if (get_cl && !clear_exc(env)) {
                jobject cl = (*env)->CallObjectMethod(env, app, get_cl);
                if (!clear_exc(env) && cl) return cl;
            }
        }
    }

    /* 兜底：若后台线程早于 mInitialApplication 赋值执行，从 mBoundApplication.info 取 ClassLoader */
    jmethodID cur_at_mid = (*env)->GetStaticMethodID(
        env, at_cls, "currentActivityThread", "()Landroid/app/ActivityThread;");
    if (!cur_at_mid || clear_exc(env)) return NULL;
    jobject at = (*env)->CallStaticObjectMethod(env, at_cls, cur_at_mid);
    if (!at || clear_exc(env)) return NULL;

    jfieldID bound_fid = (*env)->GetFieldID(
        env, at_cls, "mBoundApplication", "Landroid/app/ActivityThread$AppBindData;");
    if (!bound_fid || clear_exc(env)) return NULL;
    jobject bound = (*env)->GetObjectField(env, at, bound_fid);
    if (!bound || clear_exc(env)) return NULL;

    jclass abd_cls = (*env)->GetObjectClass(env, bound);
    jfieldID info_fid = (*env)->GetFieldID(env, abd_cls, "info", "Landroid/app/LoadedApk;");
    if (!info_fid || clear_exc(env)) return NULL;
    jobject loaded_apk = (*env)->GetObjectField(env, bound, info_fid);
    if (!loaded_apk || clear_exc(env)) return NULL;

    jclass la_cls = (*env)->GetObjectClass(env, loaded_apk);
    jmethodID la_cl_mid = (*env)->GetMethodID(
        env, la_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (!la_cl_mid || clear_exc(env)) return NULL;
    jobject cl = (*env)->CallObjectMethod(env, loaded_apk, la_cl_mid);
    if (clear_exc(env)) return NULL;
    return cl;
}

static jclass load_app_class(JNIEnv *env, jobject cl, jmethodID load_mid, const char *name) {
    jstring jname = (*env)->NewStringUTF(env, name);
    if (!jname || clear_exc(env)) return NULL;
    jclass cls = (jclass)(*env)->CallObjectMethod(env, cl, load_mid, jname);
    (*env)->DeleteLocalRef(env, jname);
    if (clear_exc(env)) return NULL;
    return cls;
}

static void unlock_miuicamera_device_gate(JNIEnv *env) {
    jobject cl = resolve_app_classloader(env);
    if (!cl) {
        ALOGW("ClassLoader not ready in JNI_OnLoad");
        return;
    }

    jclass cl_cls = (*env)->FindClass(env, "java/lang/ClassLoader");
    if (!cl_cls || clear_exc(env)) return;
    jmethodID load_mid = (*env)->GetMethodID(
        env, cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!load_mid || clear_exc(env)) return;

    jclass bool_cls = (*env)->FindClass(env, "java/lang/Boolean");
    if (!bool_cls || clear_exc(env)) return;
    jfieldID false_fid = (*env)->GetStaticFieldID(env, bool_cls, "FALSE", "Ljava/lang/Boolean;");
    if (!false_fid || clear_exc(env)) return;
    jobject bool_false = (*env)->GetStaticObjectField(env, bool_cls, false_fid);
    if (!bool_false || clear_exc(env)) return;

    /* 自适应兼容 OS4.0.0.42 (Fe.c / Bv.i) 与 OS4.0.6.0 (He.c / He.e) 的 R8 混淆门控类 */
    typedef struct {
        const char *feat_cls;
        const char *init_mid;
        const char *gate_cls;
        const char *gate_fid;
    } CamGateSpec;
    static const CamGateSpec kSpecs[] = {
        { "Fe.c", "I", "Bv.i", "a" },
        { "He.c", "I", "He.e", "a" },
    };

    for (size_t i = 0; i < sizeof(kSpecs) / sizeof(kSpecs[0]); i++) {
        jclass gate_cls = load_app_class(env, cl, load_mid, kSpecs[i].gate_cls);
        if (!gate_cls) continue;

        jfieldID gate_fid = (*env)->GetStaticFieldID(
            env, gate_cls, kSpecs[i].gate_fid, "Ljava/lang/Boolean;");
        if (!gate_fid || clear_exc(env)) continue;

        /* 先触发 Common 单例懒加载，防止后续首次访问时把门控字段重新覆盖为 TRUE */
        jclass feat_cls = load_app_class(env, cl, load_mid, kSpecs[i].feat_cls);
        if (feat_cls) {
            jmethodID i_mid = (*env)->GetStaticMethodID(
                env, feat_cls, kSpecs[i].init_mid, "()Z");
            if (i_mid && !clear_exc(env)) {
                (void)(*env)->CallStaticBooleanMethod(env, feat_cls, i_mid);
                clear_exc(env);
            }
        }

        (*env)->SetStaticObjectField(env, gate_cls, gate_fid, bool_false);
        if (!clear_exc(env)) {
            ALOGI("unlocked MiuiCamera device gate (%s.%s = Boolean.FALSE)",
                  kSpecs[i].gate_cls, kSpecs[i].gate_fid);
            return;
        }
    }
    ALOGW("no matching MiuiCamera gate class found, skipping gate override");
}

__attribute__((visibility("default")))
jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    jint ver = JNI_VERSION_1_6;
    void *orig = dlopen(ORIG_CAMOPT_PATH, RTLD_NOW | RTLD_LOCAL);
    if (orig) {
        typedef jint (*jni_onload_fn)(JavaVM *, void *);
        jni_onload_fn orig_onload = (jni_onload_fn)dlsym(orig, "JNI_OnLoad");
        if (orig_onload) {
            jint ret = orig_onload(vm, reserved);
            if (ret > 0) ver = ret;
        }
    } else {
        ALOGW("dlopen(%s) failed: %s", ORIG_CAMOPT_PATH, dlerror());
    }

    JNIEnv *env = NULL;
    if (vm && (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK && env) {
        unlock_miuicamera_device_gate(env);
    }
    return ver;
}
