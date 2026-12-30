#include <jni.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <android/log.h>

#ifndef JNI_VERSION_1_8
#define JNI_VERSION_1_8 0x00010008
#endif

#define LOG_TAG "ZeraJVM"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

typedef jint (*JNI_CreateJavaVM_t)(JavaVM **pvm, void **penv, void *args);

static int g_android_dpi = 440;

static jint JNICALL zera_native_get_android_dpi(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    const char *dpi_env = getenv("ZERA_ANDROID_DPI");
    if (dpi_env != NULL && dpi_env[0] != '\0') {
        int val = atoi(dpi_env);
        if (val > 80 && val < 1200) {
            return (jint)val;
        }
    }
    return (jint)g_android_dpi;
}

static void register_callback_bridge(JNIEnv *mc_env, FILE *logf) {
    const char *dpi_env = getenv("ZERA_ANDROID_DPI");
    if (dpi_env != NULL && dpi_env[0] != '\0') {
        int val = atoi(dpi_env);
        if (val > 80 && val < 1200) {
            g_android_dpi = val;
        }
    }

    jclass cb_class = (*mc_env)->FindClass(mc_env, "org/lwjgl/glfw/CallbackBridge");
    if (cb_class == NULL || (*mc_env)->ExceptionCheck(mc_env)) {
        (*mc_env)->ExceptionClear(mc_env);
        if (logf) {
            fprintf(logf, "[ZeraBridge] CallbackBridge class not found yet\n");
            fflush(logf);
        }
        return;
    }

    JNINativeMethod methods[] = {
        {"nativeGetAndroidDPI", "()I", (void *)zera_native_get_android_dpi}
    };

    jint reg_rc = (*mc_env)->RegisterNatives(mc_env, cb_class, methods, 1);
    if (reg_rc != JNI_OK || (*mc_env)->ExceptionCheck(mc_env)) {
        (*mc_env)->ExceptionClear(mc_env);
        if (logf) {
            fprintf(logf, "[ZeraBridge] Failed to register nativeGetAndroidDPI (rc=%d)\n", (int)reg_rc);
            fflush(logf);
        }
        return;
    }

    if (logf) {
        fprintf(logf, "[ZeraBridge] Registered CallbackBridge.nativeGetAndroidDPI=%d\n", g_android_dpi);
        fflush(logf);
    }
    LOGI("Registered CallbackBridge.nativeGetAndroidDPI=%d", g_android_dpi);
}

static void preload_companion_libs(const char *lib_dir) {
    if (!lib_dir || !lib_dir[0]) return;
    const char *libs[] = {
        "libverify.so",
        "libjava.so",
        "libzip.so",
        "libnet.so",
        "libnio.so",
        "libjli.so",
        NULL
    };
    char path[512];
    for (int i = 0; libs[i] != NULL; i++) {
        snprintf(path, sizeof(path), "%s/%s", lib_dir, libs[i]);
        void *h = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
        if (!h) {
            dlopen(libs[i], RTLD_LAZY | RTLD_GLOBAL);
        }
    }
}

static void *open_libjvm(const char *lib_dir, const char *lib_path) {
    void *handle = dlopen(lib_path, RTLD_LAZY | RTLD_GLOBAL);
    if (!handle) {
        LOGE("dlopen(%s) failed: %s", lib_path, dlerror());
        return NULL;
    }
    preload_companion_libs(lib_dir);
    return handle;
}

static void log_java_exception(JNIEnv *env, FILE *logf) {
    if (!(*env)->ExceptionCheck(env)) return;
    jthrowable exc = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    if (!exc) return;

    jclass obj_cls = (*env)->FindClass(env, "java/lang/Object");
    if (!obj_cls) return;
    jmethodID to_str = (*env)->GetMethodID(env, obj_cls, "toString", "()Ljava/lang/String;");
    if (!to_str) return;
    jstring msg = (jstring)(*env)->CallObjectMethod(env, exc, to_str);
    if (msg) {
        const char *cmsg = (*env)->GetStringUTFChars(env, msg, NULL);
        if (cmsg) {
            LOGE("Java exception: %s", cmsg);
            if (logf) {
                fprintf(logf, "[ZeraJVM] Java exception: %s\n", cmsg);
                fflush(logf);
            }
            (*env)->ReleaseStringUTFChars(env, msg, cmsg);
        }
    }
}

JNIEXPORT jint JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeSetEnv(
        JNIEnv *env, jclass clazz, jstring key, jstring value) {
    (void)clazz;
    if (!key || !value) return -1;
    const char *ck = (*env)->GetStringUTFChars(env, key, NULL);
    const char *cv = (*env)->GetStringUTFChars(env, value, NULL);
    int rc = setenv(ck, cv, 1);
    (*env)->ReleaseStringUTFChars(env, key, ck);
    (*env)->ReleaseStringUTFChars(env, value, cv);
    return (jint)rc;
}

JNIEXPORT jstring JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeTestVm(
        JNIEnv *env, jclass clazz, jstring lib_dir_j, jstring lib_path_j, jstring java_home_j) {
    (void)clazz;
    const char *lib_dir = (*env)->GetStringUTFChars(env, lib_dir_j, NULL);
    const char *lib_path = (*env)->GetStringUTFChars(env, lib_path_j, NULL);
    const char *java_home = (*env)->GetStringUTFChars(env, java_home_j, NULL);

    void *handle = open_libjvm(lib_dir, lib_path);
    if (!handle) {
        const char *err = dlerror();
        char buf[256];
        snprintf(buf, sizeof(buf), "ERR:dlopen:%s", err ? err : "unknown");
        (*env)->ReleaseStringUTFChars(env, lib_dir_j, lib_dir);
        (*env)->ReleaseStringUTFChars(env, lib_path_j, lib_path);
        (*env)->ReleaseStringUTFChars(env, java_home_j, java_home);
        return (*env)->NewStringUTF(env, buf);
    }

    JNI_CreateJavaVM_t create_vm = (JNI_CreateJavaVM_t)dlsym(handle, "JNI_CreateJavaVM");
    if (!create_vm) {
        (*env)->ReleaseStringUTFChars(env, lib_dir_j, lib_dir);
        (*env)->ReleaseStringUTFChars(env, lib_path_j, lib_path);
        (*env)->ReleaseStringUTFChars(env, java_home_j, java_home);
        return (*env)->NewStringUTF(env, "ERR:dlsym JNI_CreateJavaVM");
    }

    char home_opt[512];
    snprintf(home_opt, sizeof(home_opt), "-Djava.home=%s", java_home);

    JavaVMOption options[2];
    options[0].optionString = home_opt;
    options[1].optionString = "-Xmx128m";

    JavaVMInitArgs vm_args;
    memset(&vm_args, 0, sizeof(vm_args));
    vm_args.version = JNI_VERSION_1_8;
    vm_args.nOptions = 2;
    vm_args.options = options;
    vm_args.ignoreUnrecognized = JNI_TRUE;

    JavaVM *jvm = NULL;
    JNIEnv *mc_env = NULL;
    jint rc = create_vm(&jvm, (void **)&mc_env, &vm_args);
    if (rc != JNI_OK || !mc_env) {
        char buf[64];
        snprintf(buf, sizeof(buf), "ERR:CreateJavaVM:%d", (int)rc);
        (*env)->ReleaseStringUTFChars(env, lib_dir_j, lib_dir);
        (*env)->ReleaseStringUTFChars(env, lib_path_j, lib_path);
        (*env)->ReleaseStringUTFChars(env, java_home_j, java_home);
        return (*env)->NewStringUTF(env, buf);
    }

    jclass sys_cls = (*mc_env)->FindClass(mc_env, "java/lang/System");
    jmethodID get_prop = (*mc_env)->GetStaticMethodID(
        mc_env, sys_cls, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
    jstring ver_key = (*mc_env)->NewStringUTF(mc_env, "java.version");
    jstring vm_key = (*mc_env)->NewStringUTF(mc_env, "java.vm.name");
    jstring ver_val = (jstring)(*mc_env)->CallStaticObjectMethod(mc_env, sys_cls, get_prop, ver_key);
    jstring vm_val = (jstring)(*mc_env)->CallStaticObjectMethod(mc_env, sys_cls, get_prop, vm_key);

    const char *cv = ver_val ? (*mc_env)->GetStringUTFChars(mc_env, ver_val, NULL) : "?";
    const char *cvm = vm_val ? (*mc_env)->GetStringUTFChars(mc_env, vm_val, NULL) : "?";

    char out[256];
    snprintf(out, sizeof(out), "OK:Java %s (%s)", cv, cvm);

    if (ver_val) (*mc_env)->ReleaseStringUTFChars(mc_env, ver_val, cv);
    if (vm_val) (*mc_env)->ReleaseStringUTFChars(mc_env, vm_val, cvm);

    (*jvm)->DestroyJavaVM(jvm);

    (*env)->ReleaseStringUTFChars(env, lib_dir_j, lib_dir);
    (*env)->ReleaseStringUTFChars(env, lib_path_j, lib_path);
    (*env)->ReleaseStringUTFChars(env, java_home_j, java_home);
    return (*env)->NewStringUTF(env, out);
}

JNIEXPORT jint JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeLaunch(
        JNIEnv *env, jclass clazz,
        jstring lib_dir_j, jstring lib_path_j,
        jstring main_class_j,
        jobjectArray jvm_args_j,
        jobjectArray app_args_j,
        jstring log_file_j,
        jstring work_dir_j) {
    (void)clazz;
    const char *lib_dir = (*env)->GetStringUTFChars(env, lib_dir_j, NULL);
    const char *lib_path = (*env)->GetStringUTFChars(env, lib_path_j, NULL);
    const char *main_class = (*env)->GetStringUTFChars(env, main_class_j, NULL);
    const char *log_file = (*env)->GetStringUTFChars(env, log_file_j, NULL);
    const char *work_dir = (*env)->GetStringUTFChars(env, work_dir_j, NULL);

    if (work_dir && work_dir[0]) {
        chdir(work_dir);
    }

    int log_fd = open(log_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    FILE *logf = NULL;
    if (log_fd >= 0) {
        dup2(log_fd, STDOUT_FILENO);
        dup2(log_fd, STDERR_FILENO);
        logf = fdopen(log_fd, "w");
    }

    void *handle = open_libjvm(lib_dir, lib_path);
    if (!handle) {
        if (logf) {
            fprintf(logf, "[ZeraJVM] dlopen failed\n");
            fflush(logf);
            fclose(logf);
        }
        return -1;
    }

    JNI_CreateJavaVM_t create_vm = (JNI_CreateJavaVM_t)dlsym(handle, "JNI_CreateJavaVM");
    if (!create_vm) {
        if (logf) {
            fprintf(logf, "[ZeraJVM] dlsym JNI_CreateJavaVM failed\n");
            fflush(logf);
            fclose(logf);
        }
        return -2;
    }

    jsize n_opts = jvm_args_j ? (*env)->GetArrayLength(env, jvm_args_j) : 0;
    JavaVMOption *options = (JavaVMOption *)calloc((size_t)(n_opts > 0 ? n_opts : 1), sizeof(JavaVMOption));
    char **opt_strs = (char **)calloc((size_t)(n_opts > 0 ? n_opts : 1), sizeof(char *));

    for (jsize i = 0; i < n_opts; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, jvm_args_j, i);
        const char *cs = s ? (*env)->GetStringUTFChars(env, s, NULL) : "";
        opt_strs[i] = strdup(cs);
        options[i].optionString = opt_strs[i];
        if (s) (*env)->ReleaseStringUTFChars(env, s, cs);
    }

    JavaVMInitArgs vm_args;
    memset(&vm_args, 0, sizeof(vm_args));
    vm_args.version = JNI_VERSION_1_8;
    vm_args.nOptions = n_opts;
    vm_args.options = options;
    vm_args.ignoreUnrecognized = JNI_TRUE;

    JavaVM *jvm = NULL;
    JNIEnv *mc_env = NULL;
    jint rc = create_vm(&jvm, (void **)&mc_env, &vm_args);
    if (rc != JNI_OK || !mc_env) {
        if (logf) {
            fprintf(logf, "[ZeraJVM] JNI_CreateJavaVM failed rc=%d\n", (int)rc);
            fflush(logf);
            fclose(logf);
        }
        return -3;
    }

    register_callback_bridge(mc_env, logf);

    jclass main_cls = (*mc_env)->FindClass(mc_env, main_class);
    if (!main_cls) {
        log_java_exception(mc_env, logf);
        if (logf) fclose(logf);
        return -4;
    }

    jmethodID main_mid = (*mc_env)->GetStaticMethodID(
        mc_env, main_cls, "main", "([Ljava/lang/String;)V");
    if (!main_mid) {
        log_java_exception(mc_env, logf);
        if (logf) fclose(logf);
        return -5;
    }

    jsize n_app = app_args_j ? (*env)->GetArrayLength(env, app_args_j) : 0;
    jclass str_cls = (*mc_env)->FindClass(mc_env, "java/lang/String");
    jobjectArray jargs = (*mc_env)->NewObjectArray(mc_env, n_app, str_cls, NULL);
    for (jsize i = 0; i < n_app; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, app_args_j, i);
        const char *cs = s ? (*env)->GetStringUTFChars(env, s, NULL) : "";
        jstring jval = (*mc_env)->NewStringUTF(mc_env, cs);
        (*mc_env)->SetObjectArrayElement(mc_env, jargs, i, jval);
        if (s) (*env)->ReleaseStringUTFChars(env, s, cs);
    }

    (*mc_env)->CallStaticVoidMethod(mc_env, main_cls, main_mid, jargs);
    int exit_code = 0;
    if ((*mc_env)->ExceptionCheck(mc_env)) {
        log_java_exception(mc_env, logf);
        exit_code = -9;
    }

    if (logf) {
        fflush(logf);
        fclose(logf);
    }

    for (jsize i = 0; i < n_opts; i++) free(opt_strs[i]);
    free(opt_strs);
    free(options);

    (*env)->ReleaseStringUTFChars(env, lib_dir_j, lib_dir);
    (*env)->ReleaseStringUTFChars(env, lib_path_j, lib_path);
    (*env)->ReleaseStringUTFChars(env, main_class_j, main_class);
    (*env)->ReleaseStringUTFChars(env, log_file_j, log_file);
    (*env)->ReleaseStringUTFChars(env, work_dir_j, work_dir);
    return (jint)exit_code;
}
