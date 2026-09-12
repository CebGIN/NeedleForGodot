#include "needle_agent.h"

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>

#include <atomic>
#include <cstring>

#if defined(__linux__) || defined(__APPLE__)
#include <dlfcn.h>
#define dlopen_compat dlopen
#define dlsym_compat dlsym
#define dlclose_compat dlclose
#endif

#ifdef _WIN32
#include <windows.h>
#define RTLD_LAZY 0
static void *dlopen_compat(const char *path, int) {
  return (void *)LoadLibraryA(path);
}
static void *dlsym_compat(void *handle, const char *name) {
  return (void *)GetProcAddress((HMODULE)handle, name);
}
static void dlclose_compat(void *handle) { FreeLibrary((HMODULE)handle); }
#endif

using namespace godot;

namespace {

// Cross-platform "last dynamic-library error" string.
String _last_dl_error() {
#ifdef _WIN32
  DWORD err = GetLastError();
  if (err == 0) return "unknown error";
  LPSTR buf = nullptr;
  FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                     FORMAT_MESSAGE_IGNORE_INSERTS,
                 nullptr, err, 0, (LPSTR)&buf, 0, nullptr);
  String msg = buf ? String(buf) : String("unknown error");
  if (buf) LocalFree(buf);
  return msg;
#else
  const char *msg = dlerror();
  return msg ? String(msg) : String("unknown error");
#endif
}

}  // namespace

void NeedleAgent::_bind_methods() {
  // Methods
  ClassDB::bind_method(D_METHOD("get_default_cactus_path"), &NeedleAgent::get_default_cactus_path);

  ClassDB::bind_method(D_METHOD("get_system_prompt"), &NeedleAgent::get_system_prompt);
  ClassDB::bind_method(D_METHOD("set_system_prompt", "prompt"), &NeedleAgent::set_system_prompt);
  ADD_PROPERTY(PropertyInfo(Variant::STRING, "system_prompt"), "set_system_prompt", "get_system_prompt");

  ClassDB::bind_method(D_METHOD("get_max_new_tokens"), &NeedleAgent::get_max_new_tokens);
  ClassDB::bind_method(D_METHOD("set_max_new_tokens", "max"), &NeedleAgent::set_max_new_tokens);
  ADD_PROPERTY(PropertyInfo(Variant::INT, "max_new_tokens", PROPERTY_HINT_RANGE, "1,1024,1"), "set_max_new_tokens", "get_max_new_tokens");

  ClassDB::bind_method(D_METHOD("get_kv_window"), &NeedleAgent::get_kv_window);
  ClassDB::bind_method(D_METHOD("set_kv_window", "window"), &NeedleAgent::set_kv_window);
  ADD_PROPERTY(PropertyInfo(Variant::INT, "kv_window", PROPERTY_HINT_RANGE, "16,1024,16"), "set_kv_window", "get_kv_window");

  ClassDB::bind_method(D_METHOD("get_threads"), &NeedleAgent::get_threads);
  ClassDB::bind_method(D_METHOD("set_threads", "threads"), &NeedleAgent::set_threads);
  ADD_PROPERTY(PropertyInfo(Variant::INT, "threads", PROPERTY_HINT_RANGE, "0,16,1"), "set_threads", "get_threads");

  // Methods
  ClassDB::bind_method(D_METHOD("set_tools", "tools"), &NeedleAgent::set_tools);
  ClassDB::bind_method(D_METHOD("get_tools"), &NeedleAgent::get_tools);

  ClassDB::bind_method(D_METHOD("load_model", "path"), &NeedleAgent::load_model);
  ClassDB::bind_method(D_METHOD("complete", "text"), &NeedleAgent::complete);

  ClassDB::bind_method(D_METHOD("reset"), &NeedleAgent::reset);
  ClassDB::bind_method(D_METHOD("is_model_loaded"), &NeedleAgent::is_model_loaded);

  // Signals
  ADD_SIGNAL(MethodInfo("loaded"));
  ADD_SIGNAL(MethodInfo("failed", PropertyInfo(Variant::STRING, "error")));
}

NeedleAgent::NeedleAgent() { std::memset(output_buffer, 0, OUTPUT_BUFFER_SIZE); }
NeedleAgent::~NeedleAgent() { _unload_library(); }

// --- Property getters/setters ---

String NeedleAgent::get_default_cactus_path() const {
  return "res://addons/needle_for_godot/models/needle2.cact";
}

String NeedleAgent::get_system_prompt() const { return system_prompt; }
void NeedleAgent::set_system_prompt(const String &p_prompt) { system_prompt = p_prompt; }

int NeedleAgent::get_max_new_tokens() const { return max_new_tokens; }
void NeedleAgent::set_max_new_tokens(int p_max) { max_new_tokens = p_max; }

int NeedleAgent::get_kv_window() const { return kv_window; }
void NeedleAgent::set_kv_window(int p_window) {
  kv_window = p_window;
  if (model_loaded) WARN_PRINT("NeedleAgent: kv_window change ignored (library already loaded)");
}

int NeedleAgent::get_threads() const { return threads; }
void NeedleAgent::set_threads(int p_threads) {
  threads = p_threads;
  if (model_loaded) WARN_PRINT("NeedleAgent: threads change ignored (library already loaded)");
}

static inline bool _validate_json_syntax(const String &p_str) {
  Ref<JSON> json;
  json.instantiate();
  return json->parse(p_str) == OK;
}

String NeedleAgent::get_tools() const { return tools_json; }
void NeedleAgent::set_tools(const String &p_tools) {
  if (p_tools.is_empty()) {
    tools_json = "";
    return;
  }

  if (!_validate_json_syntax(p_tools)) {
    const String error = "set_tools: Invalid JSON syntax";
    ERR_PRINT("NeedleAgent: " + error);
    emit_signal("failed", error);
    return;
  }

  tools_json = p_tools;

  // If the model is already loaded, (re-)initialize with the new tools.
  if (model_loaded && fn_init) _reinit_needle_and_report_failure();
}

bool NeedleAgent::_try_init_needle(String &r_error) {
  if (!fn_init || tools_json.is_empty()) return true;

  int rc = fn_init(system_prompt.utf8().get_data(), tools_json.utf8().get_data(), nullptr);
  if (rc < 0) {
    r_error = String("needle_init failed with code: ") + String::num_int64(rc);
    return false;
  }
  init_done = true;
  return true;
}

// Re-runs needle_init under the lock (no-op if tools/init aren't ready) and
// emits "failed" outside the lock if it didn't succeed. Shared by set_tools()
// and reset(), which both need to re-initialize after changing state.
void NeedleAgent::_reinit_needle_and_report_failure() {
  String error;
  {
    std::lock_guard<std::mutex> lock(api_mutex);
    _try_init_needle(error); //error is recieved by reference
  }
  if (!error.is_empty()) emit_signal("failed", error);
}

// --- Platform detection ---

String NeedleAgent::_get_platform_library_name() const {
#ifdef _WIN32
  return "windows/needle.dll";
#elif defined(__APPLE__)
  return "macos/libneedle.dylib";
#else
  return "linux/libneedle.so";
#endif
}

String NeedleAgent::_find_library_path() {
  String fs_path = ProjectSettings::get_singleton()->globalize_path(
      String("res://addons/needle_for_godot/bin/").path_join(_get_platform_library_name()));
  return FileAccess::file_exists(fs_path) ? fs_path : "";
}

// --- Library loading (per-instance via a temp copy of the shared library) ---

void NeedleAgent::_setup_environment_variables() {
  OS *os = OS::get_singleton();
  if (kv_window > 0) os->set_environment("NEEDLE_KV_WINDOW", String::num_int64(kv_window));
  if (threads > 0) os->set_environment("NEEDLE_THREADS", String::num_int64(threads));
}

String NeedleAgent::_copy_to_temp_path(const String &original_path) {
  static std::atomic<uint64_t> counter{0};

  String name = String("godot_needle_agent_") +
      String::num_int64(OS::get_singleton()->get_process_id()) + "_" +
      String::num_int64(Time::get_singleton()->get_ticks_usec()) + "_" +
      String::num_int64(counter.fetch_add(1));

  String extension = original_path.get_extension();
  if (!extension.is_empty()) name += "." + extension;

  String temp_path = OS::get_singleton()->get_temp_dir().path_join(name);
  Error err = DirAccess::copy_absolute(original_path, temp_path);
  return (err == OK) ? temp_path : "";
}

bool NeedleAgent::_load_symbols() {
  fn_load = (needle_load_fn)dlsym_compat(lib_handle, "needle_load");
  fn_init = (needle_init_fn)dlsym_compat(lib_handle, "needle_init");
  fn_complete = (needle_complete_fn)dlsym_compat(lib_handle, "needle_complete");
  fn_reset = (needle_reset_fn)dlsym_compat(lib_handle, "needle_reset");
  return fn_load && fn_init && fn_complete && fn_reset;
}

void NeedleAgent::_copy_and_load_library() {
  if (lib_handle != nullptr) return;

  _setup_environment_variables();

  String original_path = _find_library_path();
  if (original_path.is_empty()) {
    ERR_PRINT("NeedleAgent: Could not find needle library. Ensure libneedle.so/dll is accessible.");
    return;
  }

  lib_copy_path = _copy_to_temp_path(original_path);
  if (lib_copy_path.is_empty()) {
    ERR_PRINT("NeedleAgent: Failed to create temporary copy of the library.");
    return;
  }

  lib_handle = dlopen_compat(lib_copy_path.utf8().get_data(), RTLD_LAZY);
  if (!lib_handle || !_load_symbols()) {
    ERR_PRINT("NeedleAgent: Failed to load library or bind symbols: " + _last_dl_error());
    _unload_library();
  }
}

void NeedleAgent::_unload_library() {
  if (lib_handle) {
    dlclose_compat(lib_handle);
    lib_handle = nullptr;
  }
  fn_load = nullptr;
  fn_init = nullptr;
  fn_complete = nullptr;
  fn_reset = nullptr;

  if (!lib_copy_path.is_empty()) {
    DirAccess::remove_absolute(lib_copy_path);
    lib_copy_path = "";
  }
}

// --- Model loading ---

void NeedleAgent::_load_model_from_file(const String &p_path) {
  Ref<FileAccess> f = FileAccess::open(p_path, FileAccess::READ);
  if (f.is_null()) {
    emit_signal("failed", String("Could not open model file: ") + p_path);
    return;
  }

  PackedByteArray data = f->get_buffer(f->get_length());
  f->close();

  String error;
  {
    std::lock_guard<std::mutex> lock(api_mutex);
    int rc = fn_load(data.ptr(), data.size());
    data = PackedByteArray();  // needle_load copies internally; free our buffer now

    if (rc < 0) {
      error = String("needle_load failed with code: ") + String::num_int64(rc);
    } else {
      model_loaded = true;
      _try_init_needle(error);  // only actually (re-)inits if tools are already set
    }
  }  // api_mutex released before emitting signals, to avoid deadlock

  if (!error.is_empty()) {
    emit_signal("failed", error);
    return;
  }
  emit_signal("loaded");
}

// --- Public methods ---

void NeedleAgent::load_model(const String &p_path) {
  if (p_path.is_empty()) {
    ERR_PRINT("NeedleAgent: load_model requires a non-empty path");
    return;
  }

  if (!model_loaded) {
    _copy_and_load_library();
    if (lib_handle == nullptr) {
      emit_signal("failed", "Needle library not found");
      return;
    }
  }

  _load_model_from_file(p_path);
}

Dictionary NeedleAgent::complete(const String &p_text) {
  Dictionary result;

  if (!model_loaded || !init_done) {
    result["type"] = "error";
    result["error"] = "Model not loaded. Call load_model() first.";
    return result;
  }
  if (tools_json.is_empty()) {
    result["type"] = "error";
    result["error"] = "No tools defined. Call set_tools() first.";
    return result;
  }

  // Reuse the class-level output buffer (no allocation per call).
  std::memset(output_buffer, 0, OUTPUT_BUFFER_SIZE);

  int rc;
  {
    std::lock_guard<std::mutex> lock(api_mutex);
    rc = fn_complete(p_text.utf8().get_data(), max_new_tokens, output_buffer, OUTPUT_BUFFER_SIZE);
  }

  if (rc < 0) {
    result["type"] = "error";
    result["error"] = String("needle_complete failed with code: ") + String::num_int64(rc);
    return result;
  }

  String response_str = String::utf8(output_buffer);
  Ref<JSON> json;
  json.instantiate();
  if (json->parse(response_str) != OK) {
    result["type"] = "error";
    result["error"] = "Failed to parse needle response: " + response_str;
    return result;
  }

  return json->get_data();
}

void NeedleAgent::reset() {
  {
    std::lock_guard<std::mutex> lock(api_mutex);
    if (fn_reset) fn_reset();
    init_done = false;
  }

  if (model_loaded && !tools_json.is_empty()) _reinit_needle_and_report_failure();
}

bool NeedleAgent::is_model_loaded() const { return model_loaded; }
