// List.Contains, IndexOf and Remove of the game's C# (Array.IndexOf<object>, Array.LastIndexOf<object>): Mono asks every object of the
// list whether it equals the one that is looked for, four calls deep. After the crash each of hundreds of zones with small things looks
// so through the list of all zones, most of a 0.1 to 0.3 s freeze. Nearly every class of the game keeps the Equals of System.Object or
// UnityEngine.Object, which is "the same object", and two delegates are equal only with the same target: those are seen here at once.
// From the first object where that does not decide, the original goes on.
// Part of runtime.cpp.
namespace {
enum Kind : uint8_t { kAsk = 1, kSame, kDelegate };
thread_local uint32_t tl_target = 0;  // where a delegate keeps its target
Kind Classify(Ctx* c, uint32_t vtable) {
    HostScope host(c, R32(c->esp));
    static thread_local uint32_t text = 0;
    if (!text) text = HeapAlloc(32);
    auto call = [&](const char* name, std::initializer_list<uint32_t> args) {
        const uint32_t f = MonoExport(name);
        return f ? GuestCallFrom(c, f, args) : 0;
    };
    auto named = [&](uint32_t klass, const char* space, const char* name) {
        const uint32_t s = klass ? call("mono_class_get_namespace", {klass}) : 0, n = klass ? call("mono_class_get_name", {klass}) : 0;
        return s && n && !strcmp(Str(s), space) && !strcmp(Str(n), name);
    };
    const uint32_t klass = R32(vtable), parent = call("mono_class_get_parent", {klass});
    if (named(parent, "System", "MulticastDelegate")) {
        if (!tl_target) {
            strcpy(Str(text), "m_target");
            const uint32_t field = call("mono_class_get_field_from_name", {klass, text});
            tl_target = field ? call("mono_field_get_offset", {field}) : 0;
        }
        return tl_target ? kDelegate : kAsk;
    }
    strcpy(Str(text), "Equals");
    for (uint32_t of = klass; of; of = call("mono_class_get_parent", {of}))  // the class that says what Equals is
        if (call("mono_class_get_method_from_name", {of, text, 1})) return named(of, "System", "Object") || named(of, "UnityEngine", "Object") ? kSame : kAsk;
    return kAsk;
}
Kind KindOf(Ctx* c, uint32_t object) {
    struct Known { uint32_t vtable; Kind kind; };
    static thread_local Known known[4096];
    const uint32_t vtable = R32(object);
    Known& k = known[(vtable * 2654435761u) >> 20];
    if (k.vtable != vtable) k = {vtable, Classify(c, vtable)};
    return k.kind;
}
template <int kStep> void Look(Ctx* c, RecompFn original) {
    const uint32_t array = Arg(c, 0), value = Arg(c, 1), start = Arg(c, 2), count = Arg(c, 3);
    const uint32_t* at = Ptr<uint32_t>(array + 0x10);
    for (uint32_t n = 0, i = start; n < count; ++n, i += kStep) {
        const uint32_t one = at[i];
        if (!one) continue;
        const Kind kind = KindOf(c, one);
        if (one == value && kind != kAsk) return Return(c, i, 0);
        if (kind == kSame) continue;
        if (kind == kDelegate && (KindOf(c, value) != kDelegate || R32(one + tl_target) != R32(value + tl_target))) continue;
        W32(c->esp + 12, i);
        W32(c->esp + 16, count - n);
        return original(c);
    }
    Return(c, ~0u, 0);
}
template <int kStep> RecompFn Search(RecompFn theirs) {  // array, value, where to start, how many
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        const uint32_t array = Arg(c, 0), value = Arg(c, 1), start = Arg(c, 2), count = Arg(c, 3), size = array ? R32(array + 0xc) : 0;
        const bool fits = kStep > 0 ? start <= size && count <= size - start : start < size && count <= start + 1;
        if (!array || !value || !fits || R32(array + 8)) return original(c);
        static const bool check = getenv("FOREST_CHECK_LISTS") != nullptr;  // the original decides, and must agree
        if (check) {
            Ctx copy = *c;
            const uint32_t args[] = {start, count};
            original(&copy);
            memcpy(Ptr<void>(c->esp + 12), args, sizeof args);
            const uint32_t theirs = copy.eax;
            Look<kStep>(c, original);
            static uint32_t runs = 0, wrong = 0;
            wrong += c->eax != theirs;
            if (++runs % 5000 == 0 || c->eax != theirs) Log("lists: %u compared, %u wrong", runs, wrong);
            return;
        }
        Look<kStep>(c, original);
    };
}
}  // namespace
RecompFn ListSearch(const std::string& name, RecompFn theirs) {
    static const bool off = getenv("FOREST_SLOW_LISTS") != nullptr;
    if (!theirs || off) return theirs;
    if (name.find("Array:IndexOf<object> (object[],object,int,int)") != std::string::npos) return Search<1>(theirs);
    if (name.find("Array:LastIndexOf<object> (object[],object,int,int)") != std::string::npos) return Search<-1>(theirs);
    return theirs;
}
