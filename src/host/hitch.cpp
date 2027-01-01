// What the main thread did during a long frame. A sampler notes its call chain every few milliseconds; when the renderer reports
// a long frame (HitchReport), the places it spent that time in go to the log, as offsets into this program and names if there
// are any (tools: atos -o <program> -l 0 <offset>). FOREST_HITCH=<ms>: from what length, 0: off. On by default on the phone.
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "guest.h"
#include "win.h"

namespace native {
namespace {
constexpr int kDepth = 160, kKept = 2048, kEveryMs = 4;
struct Sample { double at; int n; uintptr_t pc[kDepth]; };
Sample* g_samples = nullptr;
std::atomic<uint32_t> g_next{0};
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
int Limit() {
    static const int ms = getenv("FOREST_HITCH") ? atoi(getenv("FOREST_HITCH")) : M2_MOBILE ? 250 : 0;
    return ms;
}
void Take(thread_t who) {  // between suspend and resume nothing here may allocate or lock: the main thread may hold the lock
    Sample& s = g_samples[g_next.load(std::memory_order_relaxed) % kKept];
    if (thread_suspend(who) != KERN_SUCCESS) return;
    arm_thread_state64_t st;
    mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    s.n = 0;
    if (thread_get_state(who, ARM_THREAD_STATE64, thread_state_t(&st), &n) == KERN_SUCCESS) {
        s.pc[s.n++] = arm_thread_state64_get_pc(st);
        uintptr_t fp = arm_thread_state64_get_fp(st);
        while (fp && !(fp & 7) && s.n < kDepth) {
            uintptr_t two[2];
            vm_size_t got = 0;
            if (vm_read_overwrite(mach_task_self(), fp, sizeof two, vm_address_t(two), &got) != KERN_SUCCESS || !two[1]) break;
            s.pc[s.n++] = two[1] & 0x0000007fffffffffull;
            if (two[0] <= fp) break;
            fp = two[0];
        }
    }
    thread_resume(who);
    s.at = Now();
    g_next.fetch_add(1, std::memory_order_release);
}
}  // namespace

void HitchStart() {  // on the main thread
    if (!Limit()) return;
    g_samples = new Sample[kKept];
    const thread_t main = mach_thread_self();
    std::thread([main] {
        pthread_setname_np("hitch sampler");
        for (;; std::this_thread::sleep_for(std::chrono::milliseconds(kEveryMs))) Take(main);
    }).detach();
}

void HitchReport(double ms) {  // the frame that ends now took this long
    if (!g_samples || ms < Limit()) return;
    const uint32_t end = g_next.load(std::memory_order_acquire);
    const double from = Now() - ms / 1000;
    std::map<uintptr_t, std::pair<int, int>> seen;  // place -> in how many samples, how deep
    static std::unordered_map<uintptr_t, uintptr_t> start;
    std::map<uintptr_t, int> top;  // where it was itself, not on the way
    int total = 0;
    for (uint32_t i = end; i-- > 0 && end - i < kKept - 8;) {
        const Sample& s = g_samples[i % kKept];
        if (s.at < from) break;
        ++total;
        std::set<uintptr_t> here;
        for (int k = 0; k < s.n; ++k) {
            auto [it, fresh] = start.try_emplace(s.pc[k], s.pc[k]);  // dladdr is slow: once for each place
            if (Dl_info d; fresh && dladdr(reinterpret_cast<void*>(s.pc[k]), &d) && d.dli_sname) it->second = uintptr_t(d.dli_saddr);
            const uintptr_t place = it->second;
            if (!k) ++top[place];
            if (here.insert(place).second) { auto& e = seen[place]; ++e.first; e.second = std::max(e.second, s.n - k); }
        }
    }
    std::vector<std::pair<uintptr_t, std::pair<int, int>>> order(seen.begin(), seen.end());
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.second.first != b.second.first ? a.second.first > b.second.first : a.second.second < b.second.second; });
    const uintptr_t base = uintptr_t(_dyld_get_image_vmaddr_slide(0));
    std::string all;
    int shown = 0;
    for (const auto& [place, e] : order) {
        if (e.first * 100 >= total * 97) continue;  // everything passes through these
        if (shown++ == 40 || e.first * 100 < total * 8) break;
        Dl_info d;
        char b[160];
        const bool named = dladdr(reinterpret_cast<void*>(place), &d) && d.dli_sname;
        snprintf(b, sizeof b, " %d%% %s", e.first * 100 / total, named ? d.dli_sname : "");
        all += b;
        if (!named) { snprintf(b, sizeof b, "+%lx", (unsigned long)(place - base)); all += b; }
    }
    Log("hitch: %.0f ms, %d samples:%s", ms, total, all.c_str());
    std::vector<std::pair<int, uintptr_t>> own;
    for (const auto& [place, n] : top) own.push_back({n, place});
    std::sort(own.rbegin(), own.rend());
    all.clear();
    for (size_t i = 0; i < own.size() && i < 10 && own[i].first > 1; ++i) {
        Dl_info d;
        char b[160];
        if (dladdr(reinterpret_cast<void*>(own[i].second), &d) && d.dli_sname) snprintf(b, sizeof b, " %d%% %s", own[i].first * 100 / total, d.dli_sname);
        else snprintf(b, sizeof b, " %d%% +%lx", own[i].first * 100 / total, (unsigned long)(own[i].second - base));
        all += b;
    }
    Log("hitch: itself in%s", all.c_str());
}
}  // namespace native
