// The battery, the thermal status and the dimmer, through Java: an app may not read them from /sys.
#include <jni.h>
#include <pthread.h>

#include <mutex>

#include "device_status.h"
#include "logging.h"
#include "thread_annotations.h"

namespace ml2rec {
namespace {

std::mutex gMutex;
JavaVM* gVm GUARDED_BY(gMutex) = nullptr;
jobject gContext GUARDED_BY(gMutex) = nullptr;  // a global reference

constexpr jint kCurrentNow = 2;  // BatteryManager.BATTERY_PROPERTY_CURRENT_NOW
constexpr jint kCapacity = 4;    // BatteryManager.BATTERY_PROPERTY_CAPACITY
constexpr jint kMissing = INT32_MIN;

// Attaches a native core thread to ART once, preserving its pthread name, and detaches on exit.
class ThreadAttachment {
 public:
  JNIEnv* env(JavaVM* vm) {
    JNIEnv* e = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) == JNI_OK) {
      return e;
    }
    char name[16]{};
    // Passing nullptr args causes ART to rename the pthread to "Thread-N".
    JavaVMAttachArgs args{JNI_VERSION_1_6, nullptr, nullptr};
    if (pthread_getname_np(pthread_self(), name, sizeof(name)) == 0 && name[0] != '\0') {
      args.name = name;
    }
    if (vm->AttachCurrentThread(&e, &args) != JNI_OK) {
      return nullptr;
    }
    vm_ = vm;
    return e;
  }
  ~ThreadAttachment() {
    if (vm_ != nullptr) vm_->DetachCurrentThread();
  }

 private:
  JavaVM* vm_ = nullptr;
};

// The calling thread, known to the VM, with a frame of local references.
class Env {
 public:
  explicit Env(JavaVM* vm) {
    thread_local ThreadAttachment attachment;
    env_ = attachment.env(vm);
    if (env_ != nullptr && env_->PushLocalFrame(32) != 0) {
      env_->ExceptionClear();
      env_ = nullptr;
    }
  }
  ~Env() {
    if (env_ != nullptr) env_->PopLocalFrame(nullptr);
  }
  explicit operator bool() const { return env_ != nullptr; }

  // Each is null or kMissing if anything fails; a Java exception is cleared.
  jobject call(jobject object, const char* method, const char* signature, ...) {
    va_list args;
    va_start(args, signature);
    jobject result = nullptr;
    if (const jmethodID id = find(object, method, signature)) {
      result = env_->CallObjectMethodV(object, id, args);
    }
    va_end(args);
    return clear() ? nullptr : result;
  }
  jint callInt(jobject object, const char* method, const char* signature, ...) {
    va_list args;
    va_start(args, signature);
    jint result = kMissing;
    if (const jmethodID id = find(object, method, signature)) {
      result = env_->CallIntMethodV(object, id, args);
    }
    va_end(args);
    return clear() ? kMissing : result;
  }
  jobject make(const char* type, const char* argument) {
    jclass c = env_->FindClass(type);
    if (clear() || c == nullptr) return nullptr;
    const jmethodID id = env_->GetMethodID(c, "<init>", "(Ljava/lang/String;)V");
    if (clear()) return nullptr;
    jobject o = env_->NewObject(c, id, text(argument));
    return clear() ? nullptr : o;
  }
  jint setting(jobject resolver, const char* name) {
    jclass c = env_->FindClass("android/provider/Settings$System");
    if (clear() || c == nullptr || resolver == nullptr) return kMissing;
    const jmethodID id =
        env_->GetStaticMethodID(c, "getInt", "(Landroid/content/ContentResolver;Ljava/lang/String;I)I");
    if (clear()) return kMissing;
    const jint value = env_->CallStaticIntMethod(c, id, resolver, text(name), kMissing);
    return clear() ? kMissing : value;
  }
  jstring text(const char* s) {
    jstring t = env_->NewStringUTF(s);
    return clear() ? nullptr : t;
  }
  jobject newLocalRef(jobject global) {
    jobject ref = env_->NewLocalRef(global);
    return clear() ? nullptr : ref;
  }

 private:
  jmethodID find(jobject object, const char* method, const char* signature) {
    if (object == nullptr) return nullptr;
    const jmethodID id = env_->GetMethodID(env_->GetObjectClass(object), method, signature);
    return clear() ? nullptr : id;
  }
  bool clear() {
    if (!env_->ExceptionCheck()) return false;
    env_->ExceptionClear();
    return true;
  }

  JNIEnv* env_ = nullptr;
};

float scaled(jint value, float scale) {
  return value == kMissing ? DeviceStatus::kUnknown : static_cast<float>(value) * scale;
}
int32_t orUnknown(jint value) { return value == kMissing ? -1 : value; }

}  // namespace

void setAndroidContext(void* javaVm, void* context) {
  std::lock_guard<std::mutex> lock(gMutex);
  auto* vm = static_cast<JavaVM*>(javaVm);
  JNIEnv* env = nullptr;
  if (vm == nullptr || vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    LOGW("no Java environment: the device status stays unknown");
    return;
  }
  if (gContext != nullptr) env->DeleteGlobalRef(gContext);
  gVm = vm;
  gContext = env->NewGlobalRef(static_cast<jobject>(context));
}

DeviceStatus readDeviceStatus() {
  DeviceStatus s;
  JavaVM* vm = nullptr;
  {
    std::lock_guard<std::mutex> lock(gMutex);
    vm = gVm;
  }
  if (vm == nullptr) {
    return s;
  }
  Env env(vm);
  if (!env) {
    return s;
  }
  // Snapshot gContext into a local ref under gMutex so gMutex is never held across Binder IPC.
  jobject context = nullptr;
  {
    std::lock_guard<std::mutex> lock(gMutex);
    if (gContext != nullptr) {
      context = env.newLocalRef(gContext);
    }
  }
  if (context == nullptr) {
    return s;
  }
  const auto service = [&](const char* name) {
    return env.call(context, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", env.text(name));
  };
  jobject battery = service("batterymanager");
  s.batteryPercent = scaled(env.callInt(battery, "getIntProperty", "(I)I", kCapacity), 1);
  s.batteryCurrentA = scaled(env.callInt(battery, "getIntProperty", "(I)I", kCurrentNow), 1e-6f);
  // A null receiver: the last broadcast comes back at once.
  jobject intent = env.call(context, "registerReceiver",
                            "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)"
                            "Landroid/content/Intent;",
                            nullptr, env.make("android/content/IntentFilter", "android.intent.action.BATTERY_CHANGED"));
  const auto extra = [&](const char* name) {
    return env.callInt(intent, "getIntExtra", "(Ljava/lang/String;I)I", env.text(name), kMissing);
  };
  s.batteryTemperatureDegC = scaled(extra("temperature"), 0.1f);
  s.batteryVoltageV = scaled(extra("voltage"), 1e-3f);
  s.plugged = orUnknown(extra("plugged"));
  s.thermalStatus = orUnknown(env.callInt(service("power"), "getCurrentThermalStatus", "()I"));
  s.dimmerLevel = orUnknown(env.setting(
      env.call(context, "getContentResolver", "()Landroid/content/ContentResolver;"), "global_dimmer_level"));
  return s;
}

}  // namespace ml2rec
