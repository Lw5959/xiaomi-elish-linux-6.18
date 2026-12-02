/*
 * elish618_gles_shim.c — GLESv2 / GLESv3 轻量转发与顶点属性槽位兼容层
 *
 * 背景与意图：
 * 澎湃 OS 4 系统天气 (MIUIWeather / libhyper_opengl.so) 的默认全屏图元将顶点坐标放在
 * VBO attribute 1 (NDC [-1..1])、纹理 UV 放在 attribute 0 ([0..1])，但其中 12 个气象特效
 * 顶点着色器 (cloud_lite_vertex_shader_pad.glsl、star_screen_vertex_shader.glsl 等)
 * 未声明 layout(location=...)，仅写了裸 `in vec3 aPosition; in vec2 aUv;`，且引擎未调用
 * glBindAttribLocation。高通闭源驱动按逆序分配 (aUv=0, aPosition=1)，而主线 ANGLE + Turnip
 * 按声明顺序分配 (aPosition=0, aUv=1)，导致坐标与 UV 互换，夜空被缩放到右上象限并以
 * GL_REPEAT 2x2 重复平铺成 4 张图。
 *
 * 本模块透传原厂 /system/lib64/libGLESv2.so (挂载于 /system/lib64/drm/libGLESv2_orig.so，
 * 位于 Bionic default 命名空间 permitted.paths 白名单内) 的全部 846 个 GLES 接口，仅在
 * glLinkProgram 阶段检查尚未显式指定 location 且同时包含标识符 aPosition 与 aUv 的顶点着色器，
 * 为其补齐 aPosition=1、aUv=0 绑定后再执行链接。
 */

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>

#define LOG_TAG "elish618_gles"

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef char GLchar;

#define GL_ATTACHED_SHADERS     0x8B85
#define GL_SHADER_TYPE          0x8B4F
#define GL_SHADER_SOURCE_LENGTH 0x8B88
#define GL_VERTEX_SHADER        0x8B31

#include "gles_symtab.inc"

/* 供汇编跳板直接按偏移读取的真实函数指针槽位（内部隐藏符号，避免 GOT 间接寻址） */
__attribute__((visibility("hidden"), aligned(64)))
void *g_gles_slots[GLES_FORWARD_COUNT];

typedef void (*PFN_glLinkProgram)(GLuint program);
typedef void (*PFN_glGetProgramiv)(GLuint program, GLenum pname, GLint *params);
typedef void (*PFN_glGetAttachedShaders)(GLuint program, GLsizei maxCount, GLsizei *count, GLuint *shaders);
typedef void (*PFN_glGetShaderiv)(GLuint shader, GLenum pname, GLint *params);
typedef void (*PFN_glGetShaderSource)(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *source);
typedef void (*PFN_glBindAttribLocation)(GLuint program, GLuint index, const GLchar *name);

static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static PFN_glLinkProgram real_glLinkProgram = NULL;
static PFN_glGetProgramiv real_glGetProgramiv = NULL;
static PFN_glGetAttachedShaders real_glGetAttachedShaders = NULL;
static PFN_glGetShaderiv real_glGetShaderiv = NULL;
static PFN_glGetShaderSource real_glGetShaderSource = NULL;
static PFN_glBindAttribLocation real_glBindAttribLocation = NULL;

static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/* 按完整 GLSL 标识符边界匹配，避免误判包含相同子串的其他变量名 */
static bool glsl_has_ident(const char *src, const char *ident) {
    size_t len = strlen(ident);
    const char *p = src;
    while ((p = strstr(p, ident)) != NULL) {
        bool left_ok = (p == src) || !is_ident_char(p[-1]);
        bool right_ok = !is_ident_char(p[len]);
        if (left_ok && right_ok) {
            return true;
        }
        p += len;
    }
    return false;
}

static void init_real_gles(void) {
    const char *orig_path = "/system/lib64/drm/libGLESv2_orig.so";
    void *handle = dlopen(orig_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        __android_log_print(ANDROID_LOG_FATAL, LOG_TAG,
                            "dlopen(%s) failed: %s", orig_path, dlerror());
        abort();
    }

    for (int i = 0; i < GLES_FORWARD_COUNT; ++i) {
        g_gles_slots[i] = dlsym(handle, g_gles_forward_names[i]);
    }

    real_glLinkProgram = (PFN_glLinkProgram)dlsym(handle, "glLinkProgram");
    real_glGetProgramiv = (PFN_glGetProgramiv)dlsym(handle, "glGetProgramiv");
    real_glGetAttachedShaders = (PFN_glGetAttachedShaders)dlsym(handle, "glGetAttachedShaders");
    real_glGetShaderiv = (PFN_glGetShaderiv)dlsym(handle, "glGetShaderiv");
    real_glGetShaderSource = (PFN_glGetShaderSource)dlsym(handle, "glGetShaderSource");
    real_glBindAttribLocation = (PFN_glBindAttribLocation)dlsym(handle, "glBindAttribLocation");
}

__attribute__((constructor))
static void elish618_gles_ctor(void) {
    pthread_once(&g_init_once, init_real_gles);
}

__attribute__((visibility("default")))
void glLinkProgram(GLuint program) {
    pthread_once(&g_init_once, init_real_gles);

    if (program != 0 &&
        real_glGetProgramiv &&
        real_glGetAttachedShaders &&
        real_glGetShaderiv &&
        real_glGetShaderSource &&
        real_glBindAttribLocation) {
        GLint attached = 0;
        real_glGetProgramiv(program, GL_ATTACHED_SHADERS, &attached);
        if (attached > 0 && attached <= 16) {
            GLuint shaders[16];
            GLsizei count = 0;
            real_glGetAttachedShaders(program, attached, &count, shaders);
            for (GLsizei i = 0; i < count; ++i) {
                GLint stype = 0;
                real_glGetShaderiv(shaders[i], GL_SHADER_TYPE, &stype);
                if (stype != GL_VERTEX_SHADER) {
                    continue;
                }
                GLint src_len = 0;
                real_glGetShaderiv(shaders[i], GL_SHADER_SOURCE_LENGTH, &src_len);
                if (src_len <= 0 || src_len > 65536) {
                    continue;
                }
                GLchar *src = (GLchar *)malloc((size_t)src_len + 1);
                if (!src) {
                    continue;
                }
                GLsizei actual_len = 0;
                real_glGetShaderSource(shaders[i], src_len + 1, &actual_len, src);
                src[src_len] = '\0';

                if (glsl_has_ident(src, "aPosition") &&
                    glsl_has_ident(src, "aUv") &&
                    !glsl_has_ident(src, "location")) {
                    real_glBindAttribLocation(program, 1, "aPosition");
                    real_glBindAttribLocation(program, 0, "aUv");
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "bound bare vertex attribs (aPosition=1, aUv=0) for program %u",
                                        program);
                }
                free(src);
            }
        }
    }

    if (real_glLinkProgram) {
        real_glLinkProgram(program);
    }
}
