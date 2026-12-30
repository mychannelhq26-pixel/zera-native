#include <jni.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <android/log.h>

#ifndef JNI_VERSION_1_8
#define JNI_VERSION_1_8 0x00010008
#endif

#define TAG "ZeraJVM"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

typedef jint (JNICALL *CreateJavaVM_t)(JavaVM **pvm, void **penv, void *args);

static void *g_jvm_handle = NULL;
static JavaVM *g_java_vm = NULL;

static void preload_companion_libs(const char *jvm_lib_dir) {
    if (!jvm_lib_dir || !jvm_lib_dir[0]) return;
    const char *libs[] = {
        "libjli.so",
        "libverify.so",
        "libjava.so",
        "libzip.so",
        "libnet.so",
        "libnio.so",
        "libmanagement.so",
        "libawt.so",
        "libawt_headless.so",
        "libfontmanager.so",
        NULL
    };
    char path[1024];
    for (int i = 0; libs[i] != NULL; i++) {
        snprintf(path, sizeof(path), "%s/%s", jvm_lib_dir, libs[i]);
        if (access(path, R_OK) == 0) {
            void *h = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
            if (!h) {
                LOGI("preload skip %s: %s", libs[i], dlerror());
            } else {
                LOGI("preloaded %s", libs[i]);
            }
        }
    }
}

static void *open_jvm(const char *jvm_lib_dir, const char *jvm_lib_path, char *err_buf, size_t err_size) {
    if (g_jvm_handle) return g_jvm_handle;
    void *h = dlopen(jvm_lib_path, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        const char *e = dlerror();
        snprintf(err_buf, err_size, "dlopen failed: %s", e ? e : "unknown");
        LOGE("%s", err_buf);
        return NULL;
    }
    g_jvm_handle = h;
    LOGI("opened libjvm: %s", jvm_lib_path);
    preload_companion_libs(jvm_lib_dir);
    return h;
}

static void redirect_stdio_to_file(const char *log_path) {
    if (!log_path || !log_path[0]) return;
    int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        close(fd);
        setvbuf(stdout, NULL, _IONBF, 0);
        setvbuf(stderr, NULL, _IONBF, 0);
    }
}

static void log_java_exception(JNIEnv *env, const char *where) {
    if ((*env)->ExceptionCheck(env)) {
        LOGE("Java exception at %s", where);
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
}

JNIEXPORT jint JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeSetEnv(
        JNIEnv *env, jclass clazz, jstring jkey, jstring jval) {
    const char *key = (*env)->GetStringUTFChars(env, jkey, NULL);
    const char *val = (*env)->GetStringUTFChars(env, jval, NULL);
    int rc = -1;
    if (key && val) {
        rc = setenv(key, val, 1);
    }
    if (key) (*env)->ReleaseStringUTFChars(env, jkey, key);
    if (val) (*env)->ReleaseStringUTFChars(env, jval, val);
    return rc;
}

JNIEXPORT jstring JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeTestVm(
        JNIEnv *env, jclass clazz, jstring jlibDir, jstring jlibPath, jstring jjavaHome) {
    const char *lib_dir = (*env)->GetStringUTFChars(env, jlibDir, NULL);
    const char *lib_path = (*env)->GetStringUTFChars(env, jlibPath, NULL);
    const char *java_home = (*env)->GetStringUTFChars(env, jjavaHome, NULL);

    char msg[1024];
    msg[0] = '\0';

    if (java_home && java_home[0]) {
        setenv("JAVA_HOME", java_home, 1);
    }

    char err[512] = {0};
    void *h = open_jvm(lib_dir, lib_path, err, sizeof(err));
    if (!h) {
        snprintf(msg, sizeof(msg), "ERR:%s", err);
        goto done;
    }

    CreateJavaVM_t create_vm = (CreateJavaVM_t) dlsym(h, "JNI_CreateJavaVM");
    if (!create_vm) {
        snprintf(msg, sizeof(msg), "ERR:dlsym JNI_CreateJavaVM failed: %s", dlerror());
        goto done;
    }

    JNIEnv *jenv = NULL;
    if (!g_java_vm) {
        char opt_home[1024];
        snprintf(opt_home, sizeof(opt_home), "-Djava.home=%s", java_home ? java_home : "");
        JavaVMOption opts[2];
        opts[0].optionString = opt_home;
        opts[1].optionString = "-Xss1m";

        JavaVMInitArgs vm_args;
        memset(&vm_args, 0, sizeof(vm_args));
        vm_args.version = JNI_VERSION_1_8;
        vm_args.nOptions = 2;
        vm_args.options = opts;
        vm_args.ignoreUnrecognized = JNI_TRUE;

        jint res = create_vm(&g_java_vm, (void **) &jenv, &vm_args);
        if (res != JNI_OK || !jenv) {
            snprintf(msg, sizeof(msg), "ERR:JNI_CreateJavaVM returned %d", (int) res);
            goto done;
        }
    } else {
        jint res = (*g_java_vm)->AttachCurrentThread(g_java_vm, &jenv, NULL);
        if (res != JNI_OK || !jenv) {
            snprintf(msg, sizeof(msg), "ERR:AttachCurrentThread returned %d", (int) res);
            goto done;
        }
    }

    jclass sys_cls = (*jenv)->FindClass(jenv, "java/lang/System");
    if (!sys_cls) {
        snprintf(msg, sizeof(msg), "ERR:FindClass System failed");
        goto done;
    }
    jmethodID get_prop = (*jenv)->GetStaticMethodID(
        jenv, sys_cls, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
    if (!get_prop) {
        snprintf(msg, sizeof(msg), "ERR:GetStaticMethodID getProperty failed");
        goto done;
    }

    jstring k_ver = (*jenv)->NewStringUTF(jenv, "java.version");
    jstring k_vm = (*jenv)->NewStringUTF(jenv, "java.vm.name");
    jstring v_ver = (jstring) (*jenv)->CallStaticObjectMethod(jenv, sys_cls, get_prop, k_ver);
    jstring v_vm = (jstring) (*jenv)->CallStaticObjectMethod(jenv, sys_cls, get_prop, k_vm);

    const char *c_ver = v_ver ? (*jenv)->GetStringUTFChars(jenv, v_ver, NULL) : "?";
    const char *c_vm = v_vm ? (*jenv)->GetStringUTFChars(jenv, v_vm, NULL) : "?";
    snprintf(msg, sizeof(msg), "OK:Java %s (%s)", c_ver, c_vm);

    if (v_ver) (*jenv)->ReleaseStringUTFChars(jenv, v_ver, c_ver);
    if (v_vm) (*jenv)->ReleaseStringUTFChars(jenv, v_vm, c_vm);

done:
    if (lib_dir) (*env)->ReleaseStringUTFChars(env, jlibDir, lib_dir);
    if (lib_path) (*env)->ReleaseStringUTFChars(env, jlibPath, lib_path);
    if (java_home) (*env)->ReleaseStringUTFChars(env, jjavaHome, java_home);
    return (*env)->NewStringUTF(env, msg);
}

JNIEXPORT jint JNICALL
Java_com_zera_launcher_core_ZeraJvmBridge_nativeLaunch(
        JNIEnv *env, jclass clazz,
        jstring jlibDir, jstring jlibPath, jstring jmainClass,
        jobjectArray jjvmArgs, jobjectArray jappArgs,
        jstring jlogFile, jstring jworkDir) {
    const char *lib_dir = (*env)->GetStringUTFChars(env, jlibDir, NULL);
    const char *lib_path = (*env)->GetStringUTFChars(env, jlibPath, NULL);
    const char *main_cls = (*env)->GetStringUTFChars(env, jmainClass, NULL);
    const char *log_file = (*env)->GetStringUTFChars(env, jlogFile, NULL);
    const char *work_dir = (*env)->GetStringUTFChars(env, jworkDir, NULL);

    jint exit_code = -1;
    redirect_stdio_to_file(log_file);

    if (work_dir && work_dir[0]) {
        if (chdir(work_dir) != 0) {
            LOGE("chdir(%s) failed: %s", work_dir, strerror(errno));
        }
    }

    char err[512] = {0};
    void *h = open_jvm(lib_dir, lib_path, err, sizeof(err));
    if (!h) {
        fprintf(stderr, "%s\n", err);
        exit_code = -2;
        goto cleanup;
    }

    CreateJavaVM_t create_vm = (CreateJavaVM_t) dlsym(h, "JNI_CreateJavaVM");
    if (!create_vm) {
        fprintf(stderr, "dlsym JNI_CreateJavaVM failed: %s\n", dlerror());
        exit_code = -3;
        goto cleanup;
    }

    JNIEnv *jenv = NULL;
    if (!g_java_vm) {
        jsize n_opts = (*env)->GetArrayLength(env, jjvmArgs);
        JavaVMOption *opts = (JavaVMOption *) calloc((size_t) n_opts, sizeof(JavaVMOption));
        char **opt_strs = (char **) calloc((size_t) n_opts, sizeof(char *));
        if (!opts || !opt_strs) {
            free(opts);
            free(opt_strs);
            exit_code = -4;
            goto cleanup;
        }
        for (jsize i = 0; i < n_opts; i++) {
            jstring s = (jstring) (*env)->GetObjectArrayElement(env, jjvmArgs, i);
            const char *c = s ? (*env)->GetStringUTFChars(env, s, NULL) : "";
            opt_strs[i] = strdup(c ? c : "");
            opts[i].optionString = opt_strs[i];
            if (s) {
                (*env)->ReleaseStringUTFChars(env, s, c);
                (*env)->DeleteLocalRef(env, s);
            }
        }

        JavaVMInitArgs vm_args;
        memset(&vm_args, 0, sizeof(vm_args));
        vm_args.version = JNI_VERSION_1_8;
        vm_args.nOptions = n_opts;
        vm_args.options = opts;
        vm_args.ignoreUnrecognized = JNI_TRUE;

        jint res = create_vm(&g_java_vm, (void **) &jenv, &vm_args);
        for (jsize i = 0; i < n_opts; i++) free(opt_strs[i]);
        free(opt_strs);
        free(opts);

        if (res != JNI_OK || !jenv) {
            fprintf(stderr, "JNI_CreateJavaVM failed: %d\n", (int) res);
            exit_code = -5;
            goto cleanup;
        }
    } else {
        jint res = (*g_java_vm)->AttachCurrentThread(g_java_vm, &jenv, NULL);
        if (res != JNI_OK || !jenv) {
            fprintf(stderr, "AttachCurrentThread failed: %d\n", (int) res);
            exit_code = -6;
            goto cleanup;
        }
    }

    jclass target = (*jenv)->FindClass(jenv, main_cls);
    if (!target) {
        log_java_exception(jenv, "FindClass");
        fprintf(stderr, "Main class not found: %s\n", main_cls);
        exit_code = -7;
        goto cleanup;
    }

    jmethodID main_mid = (*jenv)->GetStaticMethodID(jenv, target, "main", "([Ljava/lang/String;)V");
    if (!main_mid) {
        log_java_exception(jenv, "GetStaticMethodID(main)");
        exit_code = -8;
        goto cleanup;
    }

    jclass str_cls = (*jenv)->FindClass(jenv, "java/lang/String");
    jsize n_args = (*env)->GetArrayLength(env, jappArgs);
    jobjectArray java_args = (*jenv)->NewObjectArray(jenv, n_args, str_cls, NULL);
    for (jsize i = 0; i < n_args; i++) {
        jstring s = (jstring) (*env)->GetObjectArrayElement(env, jappArgs, i);
        const char *c = s ? (*env)->GetStringUTFChars(env, s, NULL) : "";
        jstring js = (*jenv)->NewStringUTF(jenv, c ? c : "");
        (*jenv)->SetObjectArrayElement(jenv, java_args, i, js);
        (*jenv)->DeleteLocalRef(jenv, js);
        if (s) {
            (*env)->ReleaseStringUTFChars(env, s, c);
            (*env)->DeleteLocalRef(env, s);
        }
    }

    (*jenv)->CallStaticVoidMethod(jenv, target, main_mid, java_args);
    if ((*jenv)->ExceptionCheck(jenv)) {
        log_java_exception(jenv, "main()");
        exit_code = -9;
    } else {
        exit_code = 0;
    }

cleanup:
    if (lib_dir) (*env)->ReleaseStringUTFChars(env, jlibDir, lib_dir);
    if (lib_path) (*env)->ReleaseStringUTFChars(env, jlibPath, lib_path);
    if (main_cls) (*env)->ReleaseStringUTFChars(env, jmainClass, main_cls);
    if (log_file) (*env)->ReleaseStringUTFChars(env, jlogFile, log_file);
    if (work_dir) (*env)->ReleaseStringUTFChars(env, jworkDir, work_dir);
    return exit_code;
}
