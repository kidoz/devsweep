#include <nk/text/text_shaper.h>
#include <nk/widgets/data_table.h>
#include <nk_version.h>
#include <string_view>

static_assert(NK_VERSION_MAJOR == 0 && NK_VERSION_MINOR == 11 && NK_VERSION_PATCH == 0);

int main() {
#ifdef __APPLE__
    // TextField measures prefixes in points, while the renderer shapes them in pixels.
    auto shaper = nk::TextShaper::create();
    const nk::FontDescriptor font{.family = {}, .size = 13.5F};
    for (float scale : {1.0F, 2.0F, 1.0F}) {
        shaper->set_scale_factor(scale);
        const nk::FontDescriptor pixels{.family = {}, .size = font.size * scale};
        for (std::string_view path : {"/Users/example/Pro", "/Users/example/Projects/local/devsweep"}) {
            const auto run = shaper->shape(path, pixels, {0, 0, 0, 1});
            const auto end = static_cast<float>(run.bitmap_width()) / scale;
            if (shaper->measure(path, font).width != end) return 1;
            if (shaper->hit_test(path, font, end) != path.size()) return 1;
        }
    }
#endif
    auto table = nk::DataTable::create();
    table->reveal_row(0);
    return table->model() != nullptr;
}
