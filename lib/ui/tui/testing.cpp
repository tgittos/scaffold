#include "testing.hpp"

#include "core/hooks.hpp"
#include "render/painter.hpp"

namespace tui {

CellBuffer render_to_cells(Element e, int cols, int rows, const Theme& theme) {
    Scheduler sched([] { return int64_t{0}; });
    Tree tree(sched, theme, {cols, rows > 0 ? rows : 24});
    tree.set_root(std::move(e));
    tree.render();

    std::vector<CellBuffer> statics;
    std::vector<Instance*> found;
    collect_statics(tree.root_instance(), found);
    int static_rows = 0;
    for (Instance* s : found) {
        const auto& desc = std::get<StaticDesc>(s->element->props);
        for (size_t i = 0; i < desc.count; i++) {
            statics.push_back(render_to_cells(desc.render_item(i), cols, 0, theme));
            static_rows += statics.back().height();
        }
    }

    tree.layout(cols, rows > 0 ? std::optional<int>(rows) : std::nullopt);
    LayoutNode& root = tree.layout_root();
    CellBuffer live(cols, rows > 0 ? rows : root.rect.h);
    paint(tree.root_instance(), theme, live);

    CellBuffer out(cols, static_rows + live.height());
    int y = 0;
    for (const CellBuffer& part : statics) {
        for (int r = 0; r < part.height(); r++, y++) {
            for (int x = 0; x < cols; x++) out.at(x, y) = part.at(x, r);
        }
    }
    for (int r = 0; r < live.height(); r++, y++) {
        for (int x = 0; x < cols; x++) out.at(x, y) = live.at(x, r);
    }
    return out;
}

std::string render_to_string(Element e, int cols, int rows, const Theme& theme) {
    const CellBuffer c = render_to_cells(std::move(e), cols, rows, theme);
    std::string out;
    for (int y = 0; y < c.height(); y++) {
        if (y > 0) out += '\n';
        out += c.row_text(y);
    }
    return out;
}

}  // namespace tui
