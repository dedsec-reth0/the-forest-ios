// PlayMaker's FsmEvent.GetFsmEvent: every event sent by its name (SendEvent of the game's scripts) and every event of every state
// of a creature that is made is looked for through the list of all events, one string comparison after the other. Here the
// place in the list is remembered by the name, and used only while the list still has the same object with that name there.
// Whatever is not known goes to the original, also a found event that would have to become a global one.
// FOREST_SLOW_EVENTS=1: as before; FOREST_CHECK_EVENTS=1: ask the original each time and compare.
// Part of runtime.cpp.
namespace {
// Mono's String: length at 8, characters from 0xc. List<T>: array at 8, count at 0xc, version at 0x10; an array's items from 0x10.
struct Events {
    struct Place { uint32_t index, item; };
    uint32_t list = 0, name = 0, global = 0;  // List of all events; where an event keeps its name and "is global"
    std::unordered_map<std::u16string, Place> places;
};
thread_local Events tl_events;
std::u16string_view Text(uint32_t s) { return {Ptr<const char16_t>(s + 0xc), R32(s + 8)}; }
bool Learn(Ctx* c, uint32_t item) {  // from the first event the original has found
    HostScope host(c, R32(c->esp));
    static thread_local uint32_t text = 0;
    if (!text) text = HeapAlloc(32);
    const uint32_t vtable = R32(item), klass = R32(vtable);
    auto field = [&](const char* name) {
        strcpy(Str(text), name);
        const uint32_t f = MonoExport("mono_class_get_field_from_name");
        return f ? GuestCallFrom(c, f, {klass, text}) : 0;
    };
    const uint32_t offset = MonoExport("mono_field_get_offset"), get = MonoExport("mono_field_static_get_value");
    const uint32_t name = field("name"), global = field("isGlobal"), list = field("eventList");
    if (!offset || !get || !name || !global || !list) return false;
    Events& e = tl_events;
    e.name = GuestCallFrom(c, offset, {name});
    e.global = GuestCallFrom(c, offset, {global});
    W32(text, 0);
    GuestCallFrom(c, get, {vtable, list, text});
    e.list = R32(text);
    Log("events: %u in PlayMaker's list", e.list ? R32(e.list + 0xc) : 0);
    return e.list != 0;
}
uint32_t Known(uint32_t name) {
    Events& e = tl_events;
    if (!e.list) return 0;
    const auto it = e.places.find(std::u16string(Text(name)));
    if (it == e.places.end() || it->second.index >= R32(e.list + 0xc)) return 0;
    const uint32_t item = R32(R32(e.list + 8) + 0x10 + 4 * it->second.index);
    if (item != it->second.item) return 0;
    const uint32_t its = R32(item + e.name);
    return its && (its == name || Text(its) == Text(name)) ? item : 0;
}
void Keep(Ctx* c, uint32_t name, uint32_t item) {
    Events& e = tl_events;
    if (!item) return;
    if (!e.list) { static thread_local bool tried = false; if (tried) return; tried = true; if (!Learn(c, item)) return; }
    const uint32_t items = R32(e.list + 8), n = R32(e.list + 0xc);
    for (uint32_t i = 0; i < n; ++i)
        if (R32(items + 0x10 + 4 * i) == item) { e.places[std::u16string(Text(name))] = {i, item}; return; }
}
template <bool kOfEvent> RecompFn Find(RecompFn theirs) {  // by a name, or by an event with that name
    static RecompFn original;
    original = theirs;
    return [](Ctx* c) {
        const uint32_t given = Arg(c, 0);
        uint32_t name = given;
        if (kOfEvent) name = given && tl_events.list ? R32(given + tl_events.name) : 0;
        if (!name) return original(c);
        uint32_t item = Known(name);
        // An event is made global when the given one is, or when its name is among the global ones: only one that is already needs nothing.
        if (kOfEvent && item && !R8(item + tl_events.global)) item = 0;
        static const bool check = getenv("FOREST_CHECK_EVENTS") != nullptr;
        if (item && !check) return Return(c, item, 0);
        original(c);  // Mono's calls leave their arguments to the caller
        if (item) {
            static uint32_t runs = 0, wrong = 0;
            wrong += c->eax != item;
            if (++runs % 1000 == 0 || c->eax != item) Log("events: %u compared, %u wrong", runs, wrong);
        } else Keep(c, name, c->eax);
    };
}
}  // namespace
RecompFn EventSearch(const std::string& name, RecompFn theirs) {
    static const bool off = getenv("FOREST_SLOW_EVENTS") != nullptr;
    if (!theirs || off) return theirs;
    if (name.find("PlayMaker.FsmEvent:GetFsmEvent (string)") != std::string::npos) return Find<false>(theirs);
    if (name.find("PlayMaker.FsmEvent:GetFsmEvent (HutongGames.PlayMaker.FsmEvent)") != std::string::npos) return Find<true>(theirs);
    return theirs;
}
