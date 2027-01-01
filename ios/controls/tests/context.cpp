#include "../ForestTouch.h"
#include <cstdio>
#include <initializer_list>
static int failed = 0;
static void Expect(int want, std::initializer_list<const char*> lines) {
    for (const char* l : lines) forest_touch_log(l);
    if (forest_touch_context() != want) { ++failed; printf("FAIL %s: %d, want %d\n", *lines.begin(), forest_touch_context(), want); }
}
int main() {
    Expect(-1, {"World : True", "something else"});
    Expect(1, {"Input States: World : False", "Menu : True", "", "Menu : False"});
    Expect(2, {"Input States: World : True", "Menu : False", "Inventory loaded"});
    Expect(3, {"Input States: World : False", "Menu : False", "Inventory : True"});
    Expect(1, {"Input States: World : False", "Menu : True", "Inventory : True"});
    Expect(5, {"Input States: World : False", "Menu : False", "Inventory : False", "Book : True"});
    Expect(0, {"Input States: World : True", "Menu : True", "Locked : True"});
    puts(failed ? "context: failed" : "context: all checks passed");
    return failed != 0;
}
