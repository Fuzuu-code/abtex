#include <jni.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <atomic>
#include <thread>
#include <string>
#include <cstring>
#include <cstdio>
#include <unistd.h>
#include <algorithm>
#include "zygisk.hpp"
#include "lsplt.hpp"

#define TAG "abtex"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

static const char *PKG = "com.proximabeta.mf.liteuamo";
static const char *CFG = "/data/data/com.proximabeta.mf.liteuamo/files/abtex.txt";

static constexpr GLenum ANISO = 0x84FE;
static constexpr GLint NEAR_MIP_NEAR = 0x2700, LIN_MIP_NEAR = 0x2701,
                       NEAR_MIP_LIN = 0x2702, LIN_MIP_LIN = 0x2703;

// on=0 -> modul pasif (tidak mengubah apa pun). Bawaan: pasif.
static std::atomic<int> c_on{0}, c_base{0}, c_near{0}, c_minsz{256},
                        c_aniso{1}, c_cheap{1}, c_log{0};
static std::atomic<int> n_calls{0};

static void load_cfg() {
  FILE *f = fopen(CFG, "r");
  if (!f) return;
  char line[128];
  while (fgets(line, sizeof line, f)) {
    char k[32]; int v;
    if (sscanf(line, "%31[^=]=%d", k, &v) != 2) continue;
    if (!strcmp(k, "on")) c_on = v;
    else if (!strcmp(k, "base")) c_base = v;
    else if (!strcmp(k, "near")) c_near = v;
    else if (!strcmp(k, "minsz")) c_minsz = v;
    else if (!strcmp(k, "aniso")) c_aniso = v;
    else if (!strcmp(k, "cheap")) c_cheap = v;
    else if (!strcmp(k, "log")) c_log = v;
  }
  fclose(f);
}

static GLint adjust(GLenum pname, GLint v) {
  if (!c_on) return v;
  if (c_aniso && pname == ANISO) return 1;
  int n = c_near;
  if (n) {
    if (pname == GL_TEXTURE_MAG_FILTER) return GL_NEAREST;
    if (pname == GL_TEXTURE_MIN_FILTER) {
      if (n > 1 || v == GL_LINEAR) return GL_NEAREST;
      if (v == LIN_MIP_NEAR || v == NEAR_MIP_LIN || v == LIN_MIP_LIN) return NEAR_MIP_NEAR;
      return v;
    }
  }
  if (c_cheap && pname == GL_TEXTURE_MIN_FILTER && v == LIN_MIP_LIN) return LIN_MIP_NEAR;
  return v;
}

static GLfloat adjustf(GLenum pname, GLfloat v) {
  if (!c_on) return v;
  if (pname == ANISO) return c_aniso ? 1.0f : v;
  if (pname == GL_TEXTURE_MIN_FILTER || pname == GL_TEXTURE_MAG_FILTER)
    return (GLfloat)adjust(pname, (GLint)v);
  return v;
}

static void (*o_ti)(GLenum, GLenum, GLint);
static void h_ti(GLenum t, GLenum p, GLint v) {
  if (!o_ti) return;
  n_calls++;
  o_ti(t, p, adjust(p, v));
}

static void (*o_tf)(GLenum, GLenum, GLfloat);
static void h_tf(GLenum t, GLenum p, GLfloat v) {
  if (!o_tf) return;
  n_calls++;
  o_tf(t, p, adjustf(p, v));
}

static void (*o_si)(GLuint, GLenum, GLint);
static void h_si(GLuint s, GLenum p, GLint v) {
  if (!o_si) return;
  n_calls++;
  o_si(s, p, adjust(p, v));
}

static void (*o_sf)(GLuint, GLenum, GLfloat);
static void h_sf(GLuint s, GLenum p, GLfloat v) {
  if (!o_sf) return;
  n_calls++;
  o_sf(s, p, adjustf(p, v));
}

static void post_storage(GLenum t, GLsizei lv, GLsizei w, GLsizei h) {
  if (!c_on) return;
  int b = c_base;
  if (b > 0 && lv > 2 && w >= c_minsz && h >= c_minsz)
    glTexParameteri(t, GL_TEXTURE_BASE_LEVEL, std::min<int>(b, lv - 1));
  if (c_log) LOGI("STORAGE %dx%d lv=%d", w, h, lv);
}

static void (*o_ts2)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
static void h_ts2(GLenum t, GLsizei lv, GLenum f, GLsizei w, GLsizei h) {
  if (!o_ts2) return;
  o_ts2(t, lv, f, w, h);
  if (t == GL_TEXTURE_2D) post_storage(t, lv, w, h);
}

static void (*o_ts3)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei);
static void h_ts3(GLenum t, GLsizei lv, GLenum f, GLsizei w, GLsizei h, GLsizei d) {
  if (!o_ts3) return;
  o_ts3(t, lv, f, w, h, d);
  if (t == GL_TEXTURE_2D_ARRAY) post_storage(t, lv, w, h);
}

struct Fn { const char *name; void *hook; void **orig; };
static Fn FNS[] = {
  {"glTexParameteri",     (void *)h_ti,  (void **)&o_ti},
  {"glTexParameterf",     (void *)h_tf,  (void **)&o_tf},
  {"glSamplerParameteri", (void *)h_si,  (void **)&o_si},
  {"glSamplerParameterf", (void *)h_sf,  (void **)&o_sf},
  {"glTexStorage2D",      (void *)h_ts2, (void **)&o_ts2},
  {"glTexStorage3D",      (void *)h_ts3, (void **)&o_ts3},
};

// Jalur cadangan: pointer fungsi diminta lewat eglGetProcAddress / dlsym
static void *wrap(const char *n, void *p) {
  if (!n || !p) return p;
  for (auto &f : FNS)
    if (!strcmp(n, f.name)) {
      if (!*f.orig) *f.orig = p;   // jangan timpa pointer asli dari jalur PLT
      return f.hook;
    }
  return p;
}
static void *(*o_egl)(const char *);
static void *h_egl(const char *n) { return o_egl ? wrap(n, o_egl(n)) : nullptr; }
static void *(*o_dlsym)(void *, const char *);
static void *h_dlsym(void *h, const char *n) { return o_dlsym ? wrap(n, o_dlsym(h, n)) : nullptr; }

static void install() {
  for (int i = 0; i < 6000; i++) {                 // tunggu libUE4.so (sampai ~5 menit)
    for (auto &m : lsplt::MapInfo::Scan()) {
      if (m.path.find("libUE4.so") == std::string::npos) continue;
      usleep(500 * 1000);                          // beri waktu linker menyelesaikan relokasi
      for (auto &f : FNS) lsplt::RegisterHook(m.dev, m.inode, f.name, f.hook, f.orig);
      lsplt::RegisterHook(m.dev, m.inode, "eglGetProcAddress", (void *)h_egl, (void **)&o_egl);
      lsplt::RegisterHook(m.dev, m.inode, "dlsym", (void *)h_dlsym, (void **)&o_dlsym);
      LOGI("hook committed=%d", (int)lsplt::CommitHook());
      return;
    }
    usleep(50 * 1000);
  }
  LOGI("libUE4.so not found");
}

static void cfg_loop() {
  for (int i = 0;; i++) {
    load_cfg();
    if (c_log && i % 10 == 0) LOGI("on=%d base=%d near=%d minsz=%d param_calls=%d",
                                   (int)c_on, (int)c_base, (int)c_near, (int)c_minsz, (int)n_calls);
    sleep(2);
  }
}

class M : public zygisk::ModuleBase {
  zygisk::Api *api; JNIEnv *env; bool target = false;
 public:
  void onLoad(zygisk::Api *a, JNIEnv *e) override { api = a; env = e; }
  void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
    const char *n = env->GetStringUTFChars(args->nice_name, nullptr);
    target = n && !strcmp(n, PKG);
    if (n) env->ReleaseStringUTFChars(args->nice_name, n);
    if (!target) api->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
  }
  void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
    if (!target) return;
    load_cfg();
    std::thread(cfg_loop).detach();
    std::thread(install).detach();
  }
};
REGISTER_ZYGISK_MODULE(M)
