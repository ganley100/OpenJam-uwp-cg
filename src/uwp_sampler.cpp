// NBA JAM: On Fire Edition - where the console's CPU time goes
//
// fps.txt says which thread holds a core; this says what that thread is
// doing. A hundred times a second every game thread that has run since the
// last look is stopped for an instant and the address it is executing is
// noted. Recompiled guest functions are ordinary C++ functions named
// sub_<guest address>, so those addresses, looked up in the build's linker
// map (the linker-maps download of the same run), name the game's own
// functions that use the time - which is what to make faster.
//
// profile.txt in LocalState is rewritten every fifteen seconds with the
// totals since the app started: count, module+offset and thread, busiest
// first.
//
// Nothing is allocated while a thread is stopped: the address is read, the
// thread is let go, and only then is it counted. Stopping a thread that holds
// the heap lock and then allocating here would hang the game.

#include "uwp_sampler.h"

#include "uwp_platform.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>

#if WINAPI_FAMILY == WINAPI_FAMILY_APP
extern "C" __declspec(dllimport) BOOL WINAPI GetModuleHandleExW(DWORD flags, LPCWSTR name,
                                                                HMODULE* module);
#endif
#ifndef GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002
#endif
#ifndef GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 0x00000004
#endif

namespace {

// Looked up at run time: the app's import library may not offer them, and
// without them there is simply no profile.
using SuspendFn = DWORD(WINAPI*)(HANDLE);
using ResumeFn = DWORD(WINAPI*)(HANDLE);
using GetContextFn = BOOL(WINAPI*)(HANDLE, LPCONTEXT);
using ModuleNameFn = DWORD(WINAPI*)(HMODULE, LPWSTR, DWORD);

struct Api {
  SuspendFn suspend = nullptr;
  ResumeFn resume = nullptr;
  GetContextFn get_context = nullptr;
  ModuleNameFn module_name = nullptr;
};

Api LoadApi() {
  Api a;
  for (const wchar_t* dll : {L"kernelbase.dll", L"kernel32.dll"}) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, dll, &m) || !m) {
      continue;
    }
    if (!a.suspend) a.suspend = reinterpret_cast<SuspendFn>(GetProcAddress(m, "SuspendThread"));
    if (!a.resume) a.resume = reinterpret_cast<ResumeFn>(GetProcAddress(m, "ResumeThread"));
    if (!a.get_context) {
      a.get_context = reinterpret_cast<GetContextFn>(GetProcAddress(m, "GetThreadContext"));
    }
    if (!a.module_name) {
      a.module_name = reinterpret_cast<ModuleNameFn>(GetProcAddress(m, "GetModuleFileNameW"));
    }
  }
  return a;
}

uint64_t CpuTime(HANDLE h) {
  FILETIME c, e, k, u;
  if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0;
  auto v = [](const FILETIME& f) { return uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime; };
  return v(k) + v(u);
}

struct Watched {
  HANDLE handle;
  std::string name;
  uint64_t cpu = 0;
  uint16_t slot = 0;   // its name's index in the names list
};

// Each sample is keyed by the thread's slot (top 16 bits) and the address,
// so the busiest addresses can be told apart by thread.
constexpr int kSlotShift = 48;
constexpr uint64_t kAddressMask = (uint64_t(1) << kSlotShift) - 1;

void Dump(const Api& api, const std::unordered_map<uint64_t, uint32_t>& counts,
          const std::unordered_map<std::string, uint64_t>& per_thread,
          const std::vector<std::string>& names, uint64_t total, double seconds) {
  const auto local = NbaUwpLocalState();
  if (local.empty()) return;
  std::vector<std::pair<uint64_t, uint32_t>> v(counts.begin(), counts.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  if (v.size() > 4000) v.resize(4000);

  FILE* f = nullptr;
  if (_wfopen_s(&f, (local / "profile.txt").c_str(), L"w") != 0 || !f) return;
  std::fprintf(f, "# %llu samples over %.0f s; count, module+offset, thread\n",
               static_cast<unsigned long long>(total), seconds);
  std::vector<std::pair<std::string, uint64_t>> threads(per_thread.begin(), per_thread.end());
  std::sort(threads.begin(), threads.end(),
            [](const auto& a, const auto& b) { return a.second > b.second; });
  for (const auto& t : threads) {
    std::fprintf(f, "# thread %s: %llu\n", t.first.c_str(),
                 static_cast<unsigned long long>(t.second));
  }
  // One module lookup per distinct module range, not per address.
  struct Mod {
    uintptr_t base;
    std::string name;
  };
  std::vector<Mod> mods;
  for (const auto& [key, n] : v) {
    const uint64_t rip = key & kAddressMask;
    const size_t slot = size_t(key >> kSlotShift);
    HMODULE m = nullptr;
    std::string name = "?";
    uintptr_t base = 0;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(rip), &m) &&
        m) {
      base = reinterpret_cast<uintptr_t>(m);
      auto it = std::find_if(mods.begin(), mods.end(), [&](const Mod& x) { return x.base == base; });
      if (it == mods.end()) {
        wchar_t buf[MAX_PATH]{};
        std::string mn = "?";
        if (api.module_name && api.module_name(m, buf, MAX_PATH)) {
          std::wstring w(buf);
          const size_t slash = w.find_last_of(L"\\/");
          if (slash != std::wstring::npos) w = w.substr(slash + 1);
          mn.assign(w.begin(), w.end());
        }
        mods.push_back({base, mn});
        it = mods.end() - 1;
      }
      name = it->name;
    }
    std::fprintf(f, "%u %s+0x%llx %s\n", n, name.c_str(),
                 static_cast<unsigned long long>(rip - base),
                 slot < names.size() ? names[slot].c_str() : "?");
  }
  std::fclose(f);
}

void Run(rex::Runtime* runtime) {
  const Api api = LoadApi();
  if (!api.suspend || !api.resume || !api.get_context) {
    REXLOG_WARN("profile: thread sampling is not available on this system");
    return;
  }
  REXLOG_INFO("profile: sampling the game's threads into profile.txt");
  std::unordered_map<uint64_t, uint32_t> counts;
  counts.reserve(1 << 16);
  std::unordered_map<std::string, uint64_t> per_thread;
  std::vector<Watched> watched;
  std::vector<std::string> names;   // slot -> thread name, never shrinks
  uint64_t total = 0;
  const auto start = std::chrono::steady_clock::now();
  auto last_list = start - std::chrono::hours(1);
  auto last_dump = start;
  for (;;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto now = std::chrono::steady_clock::now();
    if (now - last_list > std::chrono::seconds(2)) {
      last_list = now;
      std::vector<Watched> fresh;
      if (auto* ks = runtime->kernel_state()) {
        for (auto& t : ks->object_table()->GetObjectsByType<rex::system::XThread>()) {
          rex::thread::Thread* native = t->thread();
          if (!native) continue;
          HANDLE h = static_cast<HANDLE>(native->native_handle());
          Watched w{h, native->name(), 0, 0};
          // No spaces: profile.txt is read a word at a time.
          for (char& ch : w.name) {
            if (ch == ' ') ch = '_';
          }
          auto at = std::find(names.begin(), names.end(), w.name);
          if (at == names.end() && names.size() < 0xFFFF) {
            names.push_back(w.name);
            at = names.end() - 1;
          }
          w.slot = at == names.end() ? 0 : uint16_t(at - names.begin());
          for (const Watched& o : watched) {
            if (o.handle == h) w.cpu = o.cpu;
          }
          fresh.push_back(std::move(w));
        }
      }
      watched = std::move(fresh);
    }
    for (Watched& w : watched) {
      // Only a thread that has run since the last look: one that is waiting
      // costs nothing and says nothing.
      const uint64_t cpu = CpuTime(w.handle);
      if (cpu == w.cpu) continue;
      w.cpu = cpu;
      if (api.suspend(w.handle) == DWORD(-1)) continue;
      CONTEXT ctx{};
      ctx.ContextFlags = CONTEXT_CONTROL;
      const BOOL got = api.get_context(w.handle, &ctx);
      api.resume(w.handle);
      if (!got) continue;
      ++counts[(uint64_t(w.slot) << kSlotShift) | (ctx.Rip & kAddressMask)];
      ++per_thread[w.name];
      ++total;
    }
    if (now - last_dump > std::chrono::seconds(15)) {
      last_dump = now;
      Dump(api, counts, per_thread, names, total,
           std::chrono::duration<double>(now - start).count());
    }
  }
}

}  // namespace

void NbaSamplerStart(rex::Runtime* runtime) {
  if (!runtime) return;
  std::thread(Run, runtime).detach();
}
