#include <nk/widgets/data_table.h>
#include <nk_version.h>

static_assert(NK_VERSION_MAJOR == 0 && NK_VERSION_MINOR == 10 && NK_VERSION_PATCH == 0);

int main() {
    auto table = nk::DataTable::create();
    table->reveal_row(0);
    return table->model() != nullptr;
}
