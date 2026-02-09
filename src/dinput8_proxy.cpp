#include <windows.h>
#include <dinput.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
using MountPakFn = std::uint64_t(__cdecl*)(void* fs_ctx, const char* mount_point, const char* pak_path, int flags);

constexpr std::uintptr_t kMountPakRva = 0x00C54D20;

HMODULE g_real_dinput8 = nullptr;
DirectInput8CreateFn g_real_direct_input8_create = nullptr;

std::mutex g_log_mutex;
FILE* g_log_file = nullptr;

struct ModPakEntry {
  int priority = 0;
  std::string mount_point;
  std::string pak_path;
  int flags = -2;
  std::size_t line = 0;
};

struct Detour32 {
  bool installed = false;
  std::uint8_t original[5] = {0};
  void* target = nullptr;
  void* trampoline = nullptr;

  static bool WriteJump(void* from, const void* to) {
    const auto from_addr = reinterpret_cast<std::uintptr_t>(from);
    const auto to_addr = reinterpret_cast<std::uintptr_t>(to);
    const auto rel = static_cast<std::intptr_t>(to_addr - (from_addr + 5));
    if (rel < INT32_MIN || rel > INT32_MAX) {
      return false;
    }

    DWORD old_protect = 0;
    if (!VirtualProtect(from, 5, PAGE_EXECUTE_READWRITE, &old_protect)) {
      return false;
    }

    auto* p = reinterpret_cast<std::uint8_t*>(from);
    p[0] = 0xE9;
    *reinterpret_cast<std::int32_t*>(p + 1) = static_cast<std::int32_t>(rel);

    DWORD restore = 0;
    VirtualProtect(from, 5, old_protect, &restore);
    FlushInstructionCache(GetCurrentProcess(), from, 5);
    return true;
  }

  bool Install(void* target_fn, void* hook_fn) {
    if (installed) {
      return true;
    }

    target = target_fn;
    std::memcpy(original, target, sizeof(original));

    trampoline = VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!trampoline) {
      return false;
    }

    std::memcpy(trampoline, original, sizeof(original));
    if (!WriteJump(reinterpret_cast<std::uint8_t*>(trampoline) + 5,
                   reinterpret_cast<std::uint8_t*>(target) + 5)) {
      VirtualFree(trampoline, 0, MEM_RELEASE);
      trampoline = nullptr;
      return false;
    }

    if (!WriteJump(target, hook_fn)) {
      VirtualFree(trampoline, 0, MEM_RELEASE);
      trampoline = nullptr;
      return false;
    }

    installed = true;
    return true;
  }

  void Remove() {
    if (!installed || !target) {
      return;
    }

    DWORD old_protect = 0;
    if (VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &old_protect)) {
      std::memcpy(target, original, sizeof(original));
      DWORD restore = 0;
      VirtualProtect(target, 5, old_protect, &restore);
      FlushInstructionCache(GetCurrentProcess(), target, 5);
    }

    if (trampoline) {
      VirtualFree(trampoline, 0, MEM_RELEASE);
      trampoline = nullptr;
    }

    installed = false;
  }
};

Detour32 g_mount_pak_detour;
MountPakFn g_mount_pak_original = nullptr;

std::atomic<bool> g_mods_mounted{false};
thread_local bool g_in_custom_mount = false;

std::filesystem::path GameDir() {
  wchar_t buf[MAX_PATH] = {0};
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return std::filesystem::current_path();
  }
  return std::filesystem::path(buf).parent_path();
}

std::filesystem::path ModsDir() {
  return GameDir() / "mods";
}

void EnsureLogOpen() {
  if (g_log_file) {
    return;
  }

  std::error_code ec;
  std::filesystem::create_directories(ModsDir(), ec);

  const auto log_path = ModsDir() / "koa_pak_hook.log";
  g_log_file = _wfopen(log_path.c_str(), L"a");
}

void Logf(const char* fmt, ...) {
  std::lock_guard<std::mutex> lock(g_log_mutex);
  EnsureLogOpen();
  if (!g_log_file) {
    return;
  }

  SYSTEMTIME st;
  GetLocalTime(&st);
  std::fprintf(g_log_file, "[%04u-%02u-%02u %02u:%02u:%02u] ",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

  va_list args;
  va_start(args, fmt);
  std::vfprintf(g_log_file, fmt, args);
  va_end(args);

  std::fprintf(g_log_file, "\n");
  std::fflush(g_log_file);
}

std::string Trim(std::string s) {
  const auto is_space = [](unsigned char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
  };

  while (!s.empty() && is_space(static_cast<unsigned char>(s.front()))) {
    s.erase(s.begin());
  }
  while (!s.empty() && is_space(static_cast<unsigned char>(s.back()))) {
    s.pop_back();
  }
  return s;
}

std::vector<std::string> Split(std::string_view line, char delim) {
  std::vector<std::string> out;
  std::size_t pos = 0;
  while (pos <= line.size()) {
    const auto next = line.find(delim, pos);
    if (next == std::string_view::npos) {
      out.emplace_back(line.substr(pos));
      break;
    }
    out.emplace_back(line.substr(pos, next - pos));
    pos = next + 1;
  }
  return out;
}

bool ParseInt(const std::string& s, int& out) {
  char* end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  if (!end || *end != '\0') {
    return false;
  }
  out = static_cast<int>(v);
  return true;
}

std::vector<ModPakEntry> LoadManifest() {
  std::vector<ModPakEntry> entries;

  const auto manifest_path = ModsDir() / "load_order.txt";
  std::ifstream in(manifest_path);
  if (!in.is_open()) {
    Logf("manifest not found: %ls", manifest_path.c_str());
    return entries;
  }

  std::string raw;
  std::size_t line_no = 0;
  while (std::getline(in, raw)) {
    ++line_no;

    const auto hash_pos = raw.find('#');
    if (hash_pos != std::string::npos) {
      raw = raw.substr(0, hash_pos);
    }

    auto line = Trim(raw);
    if (line.empty()) {
      continue;
    }

    auto parts = Split(line, ';');
    for (auto& p : parts) {
      p = Trim(p);
    }

    if (parts.size() < 3) {
      Logf("line %zu ignored (need at least 3 fields): %s", line_no, line.c_str());
      continue;
    }

    ModPakEntry e;
    e.line = line_no;

    if (!ParseInt(parts[0], e.priority)) {
      Logf("line %zu ignored (bad priority): %s", line_no, parts[0].c_str());
      continue;
    }

    e.mount_point = parts[1].empty() ? "/gamebuild" : parts[1];
    e.pak_path = parts[2];
    if (e.pak_path.empty()) {
      Logf("line %zu ignored (empty pak path)", line_no);
      continue;
    }

    if (parts.size() >= 4 && !parts[3].empty()) {
      if (!ParseInt(parts[3], e.flags)) {
        Logf("line %zu bad flags '%s', using -2", line_no, parts[3].c_str());
        e.flags = -2;
      }
    }

    entries.push_back(std::move(e));
  }

  std::stable_sort(entries.begin(), entries.end(), [](const ModPakEntry& a, const ModPakEntry& b) {
    return a.priority < b.priority;
  });

  Logf("loaded %zu manifest entries", entries.size());
  return entries;
}

std::uint32_t HighError(std::uint64_t ret) {
  return static_cast<std::uint32_t>((ret >> 32) & 0xFFFFFFFFu);
}

bool IsMountTrigger(const char* mount_point, const char* pak_path) {
  if (!mount_point || !pak_path) {
    return false;
  }
  if (std::strcmp(mount_point, "/gamebuild") != 0) {
    return false;
  }
  return std::strcmp(pak_path, "/data/patch_0.pak") == 0 ||
         std::strcmp(pak_path, "/dlcdata/dlc_mit_0.pak") == 0;
}

void MountManifestPaks(void* fs_ctx) {
  const auto entries = LoadManifest();
  for (const auto& e : entries) {
    const std::uint64_t ret = g_mount_pak_original(fs_ctx, e.mount_point.c_str(), e.pak_path.c_str(), e.flags);
    const auto err = HighError(ret);
    if (err == 0 || err == 9) {
      Logf("mounted (line %zu): prio=%d mount=%s pak=%s flags=%d handle=0x%08X", e.line, e.priority,
           e.mount_point.c_str(), e.pak_path.c_str(), e.flags, static_cast<unsigned int>(ret & 0xFFFFFFFFu));
    } else {
      Logf("mount FAILED (line %zu): prio=%d mount=%s pak=%s flags=%d err=%u", e.line, e.priority,
           e.mount_point.c_str(), e.pak_path.c_str(), e.flags, static_cast<unsigned int>(err));
    }
  }
}

std::uint64_t __cdecl HookMountPak(void* fs_ctx, const char* mount_point, const char* pak_path, int flags) {
  const std::uint64_t ret = g_mount_pak_original(fs_ctx, mount_point, pak_path, flags);

  if (g_in_custom_mount || g_mods_mounted.load(std::memory_order_acquire)) {
    return ret;
  }

  if (!IsMountTrigger(mount_point, pak_path)) {
    return ret;
  }

  g_in_custom_mount = true;
  Logf("triggered on mount=%s pak=%s flags=%d", mount_point ? mount_point : "(null)",
       pak_path ? pak_path : "(null)", flags);
  MountManifestPaks(fs_ctx);
  g_mods_mounted.store(true, std::memory_order_release);
  g_in_custom_mount = false;
  return ret;
}

bool LoadRealDinput8() {
  if (g_real_direct_input8_create) {
    return true;
  }

  wchar_t sysdir[MAX_PATH] = {0};
  const UINT n = GetSystemDirectoryW(sysdir, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return false;
  }

  std::wstring path(sysdir);
  path += L"\\dinput8.dll";
  g_real_dinput8 = LoadLibraryW(path.c_str());
  if (!g_real_dinput8) {
    return false;
  }

  g_real_direct_input8_create = reinterpret_cast<DirectInput8CreateFn>(
      GetProcAddress(g_real_dinput8, "DirectInput8Create"));
  return g_real_direct_input8_create != nullptr;
}

bool InstallPakMountHook() {
  auto* exe = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
  if (!exe) {
    Logf("GetModuleHandleW(nullptr) failed");
    return false;
  }

  auto* target = exe + kMountPakRva;

  const std::uint8_t expected[5] = {0x83, 0xEC, 0x08, 0x53, 0x55};
  if (std::memcmp(target, expected, sizeof(expected)) != 0) {
    Logf("mount function prologue mismatch at RVA 0x%08X; hook disabled", static_cast<unsigned int>(kMountPakRva));
    return false;
  }

  if (!g_mount_pak_detour.Install(target, reinterpret_cast<void*>(&HookMountPak))) {
    Logf("detour install failed");
    return false;
  }

  g_mount_pak_original = reinterpret_cast<MountPakFn>(g_mount_pak_detour.trampoline);
  Logf("detour installed at RVA 0x%08X", static_cast<unsigned int>(kMountPakRva));
  return true;
}

DWORD WINAPI InitThread(LPVOID) {
  EnsureLogOpen();
  Logf("koa_pak_hook init start");

  if (!LoadRealDinput8()) {
    Logf("failed to load system dinput8.dll");
  }

  InstallPakMountHook();
  return 0;
}

}  // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(
    HINSTANCE hinst,
    DWORD dwVersion,
    REFIID riidltf,
    LPVOID* ppvOut,
    LPUNKNOWN punkOuter) {
  if (!LoadRealDinput8()) {
    return E_FAIL;
  }
  return g_real_direct_input8_create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hinst);
    HANDLE t = CreateThread(nullptr, 0, &InitThread, nullptr, 0, nullptr);
    if (t) {
      CloseHandle(t);
    }
  } else if (reason == DLL_PROCESS_DETACH) {
    g_mount_pak_detour.Remove();
    if (g_log_file) {
      std::fclose(g_log_file);
      g_log_file = nullptr;
    }
    if (g_real_dinput8) {
      FreeLibrary(g_real_dinput8);
      g_real_dinput8 = nullptr;
      g_real_direct_input8_create = nullptr;
    }
  }
  return TRUE;
}
