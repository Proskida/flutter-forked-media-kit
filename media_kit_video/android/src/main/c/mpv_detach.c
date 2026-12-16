#include <dlfcn.h>
#include <jni.h>
#include <stdint.h>

typedef struct mpv_handle mpv_handle;
typedef void (*set_wakeup_callback_fn)(mpv_handle *, void (*)(void *), void *);
typedef int (*command_async_fn)(mpv_handle *, uint64_t, const char **);

// Leaves the handle allocated: in debug builds, an isolate that outlives the engine and the next
// engine's NativeReferenceHolder still use it.
JNIEXPORT void JNICALL
Java_com_alexmercerind_media_1kit_1video_Mpv_detach(JNIEnv *env, jclass clazz, jlong handle) {
  (void)env;
  (void)clazz;
  // media_kit has already loaded libmpv.so if there is a handle.
  void *libmpv = dlopen("libmpv.so", RTLD_NOW | RTLD_NOLOAD);
  if (libmpv != NULL) {
    set_wakeup_callback_fn set_wakeup_callback =
        (set_wakeup_callback_fn)dlsym(libmpv, "mpv_set_wakeup_callback");
    command_async_fn command_async = (command_async_fn)dlsym(libmpv, "mpv_command_async");
    if (set_wakeup_callback != NULL && command_async != NULL) {
      mpv_handle *ctx = (mpv_handle *)(intptr_t)handle;
      const char *quit[] = {"quit", NULL};
      set_wakeup_callback(ctx, NULL, NULL);
      command_async(ctx, 0, quit);
    }
    dlclose(libmpv);
  }
}
