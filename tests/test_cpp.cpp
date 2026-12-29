#include "dupe/dupe.h"

#include <string_view>

int main()
{
    bool ok = std::string_view{dupe_status_text(DUPE_OK)} == "finished";
    ok = ok && dupe_scan(nullptr, nullptr, nullptr, nullptr) == DUPE_ERR_ARGUMENT;
    return ok ? 0 : 1;
}
