#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/algorithm/tiled/dwindle/DwindleAlgorithm.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

using Controller = Layout::Supplementary::CDragStateController;
using Target = Layout::ITarget;
using Corner = Layout::eRectCorner;
using Dwindle = Layout::Tiled::CDwindleAlgorithm;
using Node = Layout::Tiled::SDwindleNodeData;
namespace {
constexpr double LEFT_RIGHT_INSERTION_BAND = 0.20;

double topBottomInsertionBand(double height) {
    // Height is in logical pixels, so the zones scale with the display.
    if (height <= 320)
        return std::lerp(0.44, 0.38, std::clamp((height - 160) / 160, 0.0, 1.0));
    return std::lerp(0.38, 0.30, std::clamp((height - 320) / 320, 0.0, 1.0));
}

CFunctionHook *beginHook, *moveHook, *endHook, *floatHook;
WP<Target> adjacent;
CBox original, neighbor;
WP<Target> centeredTarget;
CHyprSignalListener centerListener;
WP<Target> tiledDrag, keepTiledDuringPickup;
CBox draggedSlot;
enum class Edge { Top, Bottom, Left, Right };
struct Insertion {
    WP<Target> target;
    Edge edge;
};
std::optional<Insertion> insertion;
std::optional<CBox> pendingInsertionBox;

std::pair<CBox, CBox> splitBox(const CBox& box, bool stacked, double ratio) {
    const double width = stacked ? box.w : box.w * ratio / 2;
    const double height = stacked ? box.h * ratio / 2 : box.h;
    return {{box.x, box.y, width, height},
            {box.x + (stacked ? 0 : width), box.y + (stacked ? height : 0),
             stacked ? width : box.w - width, stacked ? box.h - height : height}};
}

void showInsertion(const SP<Node>& node, const CBox& box, const SP<Target>& dragged,
                   const SP<Target>& destination, Edge edge) {
    if (!node)
        return;
    if (node->isNode) {
        auto first = node->children[0].lock();
        auto second = node->children[1].lock();
        if (!first || !second)
            return;
        if (first->pTarget.lock() == dragged)
            return showInsertion(second, box, dragged, destination, edge);
        if (second->pTarget.lock() == dragged)
            return showInsertion(first, box, dragged, destination, edge);
        const auto [firstBox, secondBox] = splitBox(box, node->splitTop, node->splitRatio);
        showInsertion(first, firstBox, dragged, destination, edge);
        showInsertion(second, secondBox, dragged, destination, edge);
        return;
    }
    const auto tile = node->pTarget.lock();
    if (!tile || tile == dragged)
        return;
    if (tile != destination) {
        tile->setPositionGlobal(box);
        return;
    }
    static auto defaultRatio = CConfigValue<Config::FLOAT>("dwindle:default_split_ratio");
    const bool stacked = edge == Edge::Top || edge == Edge::Bottom;
    const bool draggedFirst = edge == Edge::Top || edge == Edge::Left;
    const auto [firstBox, secondBox] = splitBox(box, stacked, std::clamp<double>(*defaultRatio, 0.1, 1.9));
    tile->setPositionGlobal(draggedFirst ? secondBox : firstBox);
    pendingInsertionBox = draggedFirst ? firstBox : secondBox;
}

void commitInsertion(const SP<Target>& dragged, const SP<Target>& destination, Edge edge) {
    const auto space = dragged->space();
    const auto window = dragged->window();
    if (!space || !window || !destination || destination->space() != space ||
        dragged->floating() || destination->floating())
        return;
    const char* direction = "preselect up";
    switch (edge) {
        case Edge::Top: break;
        case Edge::Bottom: direction = "preselect down"; break;
        case Edge::Left: direction = "preselect left"; break;
        case Edge::Right: direction = "preselect right"; break;
    }
    if (!space->layoutMsg(direction))
        return;

    auto& position = window->positionAnimation();
    const auto start = position->value();
    const auto workArea = space->workArea();
    const auto size = window->sizeAnimation()->value();
    space->remove(dragged);
    // Keep the detached surface out of Dwindle's synchronous hit test.
    position->setValue(workArea.pos() - size - Vector2D{64, 64});
    space->move(dragged, destination->position().middle());
    space->recalculate();
    position->setValue(start);
    static_cast<void>(space->layoutMsg("preselect reset"));
}

void changeFloatingMode(Layout::CLayoutManager* manager, SP<Target> target) {
    if (keepTiledDuringPickup.lock() == target)
        return;
    reinterpret_cast<void (*)(Layout::CLayoutManager*, SP<Target>)>(floatHook->m_original)(manager, target);
}

void centerDraggedWindow() {
    const auto target = centeredTarget.lock();
    if (!target || (!target->floating() && tiledDrag.lock() != target))
        return;
    const auto window = target->window();
    if (!window || !window->mapped())
        return;
    if (pendingInsertionBox && insertion && tiledDrag.lock() == target) {
        const auto destination = insertion->target.lock();
        const auto neighborWindow = destination ? destination->window() : nullptr;
        if (neighborWindow) {
            const auto& position = neighborWindow->positionAnimation();
            const auto& size = neighborWindow->sizeAnimation();
            constexpr double toleranceSquared = 16;
            if (position->value().distanceSq(position->goal()) <= toleranceSquared &&
                size->value().distanceSq(size->goal()) <= toleranceSquared) {
                const auto box = std::exchange(pendingInsertionBox, std::nullopt);
                target->setPositionGlobal(*box);
            }
        }
    }
    const auto position = g_pInputManager->getMouseCoordsInternal() - window->sizeAnimation()->value() / 2;
    if (window->positionAnimation()->value() != position) {
        target->damageEntire();
        window->positionAnimation()->setValueAndWarp(position);
        target->damageEntire();
    }
}
bool preview = false;
std::optional<bool> swapOnDrop;
bool swapped = false;

void begin(Controller* controller, SP<Target> target, eMouseBindMode mode, std::optional<Corner> edge, bool exclusive) {
    adjacent.reset();
    centeredTarget.reset();
    tiledDrag.reset();
    insertion.reset();
    pendingInsertionBox.reset();
    swapOnDrop.reset();
    swapped = false;
    preview = false;
    if (mode == MBIND_MOVE && target && !target->floating() && target->space()) {
        for (const auto& candidate : target->space()->targets()) {
            auto tile = candidate.lock();
            if (!tile || tile == target || tile->floating())
                continue;
            if (!adjacent.expired()) {
                adjacent.reset();
                tiledDrag = target;
                draggedSlot = target->position();
                break;
            }
            adjacent = tile;
            neighbor = tile->position();
        }
        original = target->position();

    }
    keepTiledDuringPickup = tiledDrag;
    reinterpret_cast<void (*)(Controller*, SP<Target>, eMouseBindMode, std::optional<Corner>, bool)>(
        beginHook->m_original)(controller, target, mode, edge, exclusive);
    keepTiledDuringPickup.reset();
    if (auto tile = adjacent.lock(); tile && controller->draggingTiled()) {
        tile->damageEntire();
        tile->setPositionGlobal(neighbor);
        tile->damageEntire();
        preview = true;
    }
}

void moveAmongTiles(const SP<Target>& dragged, const Vector2D& point) {
    const auto space = dragged->space();
    if (!space)
        return;

    const auto algorithm = space->algorithm();
    auto* dwindle = algorithm ? dynamic_cast<Dwindle*>(algorithm->tiledAlgo().get()) : nullptr;
    SP<Target> swapWith;
    std::optional<Insertion> nextInsertion;
    for (const auto& candidate : space->targets()) {
        auto tile = candidate.lock();
        if (!tile || tile == dragged || tile->floating())
            continue;
        const auto node = dwindle ? dwindle->getNodeFromWindow(tile->window()) : nullptr;
        const auto box = node ? node->box : tile->position();
        if (!box.containsPoint(point))
            continue;
        const auto direction = box.middle() - draggedSlot.middle();
        const auto offset = point - box.middle();
        const bool horizontal = std::abs(direction.x) / box.w > std::abs(direction.y) / box.h;
        const double cross = horizontal ? offset.y / box.h : offset.x / box.w;
        const double edgeBand = horizontal ? topBottomInsertionBand(box.h) : LEFT_RIGHT_INSERTION_BAND;
        if (node && std::abs(cross) > 0.5 - edgeBand) {
            const auto edge = horizontal ? (cross < 0 ? Edge::Top : Edge::Bottom)
                                         : (cross < 0 ? Edge::Left : Edge::Right);
            nextInsertion = Insertion{tile, edge};
            break;
        }
        const double axis = horizontal ? direction.x : direction.y;
        const double progress = horizontal ? offset.x : offset.y;
        if (axis != 0 && (axis > 0 ? progress >= 0 : progress <= 0))
            swapWith = tile;
        break;
    }
    const bool sameInsertion = insertion && nextInsertion &&
        insertion->target == nextInsertion->target && insertion->edge == nextInsertion->edge;
    if (!sameInsertion) {
        pendingInsertionBox.reset();
        if (insertion)
            space->recalculate();
    }
    if (nextInsertion && !sameInsertion && dwindle) {
        auto root = dwindle->getNodeFromWindow(dragged->window());
        while (root && root->pParent)
            root = root->pParent.lock();
        if (root)
            showInsertion(root, root->box, dragged, nextInsertion->target.lock(), nextInsertion->edge);
    }
    insertion = nextInsertion;
    if (swapWith) {
        space->swap(dragged, swapWith);
        space->recalculate();
        draggedSlot = dragged->position();
    }

    centeredTarget = dragged;
    centerDraggedWindow();
}

void move(Controller* controller, const Vector2D& point) {
    const auto nativeMove = reinterpret_cast<void (*)(Controller*, const Vector2D&)>(moveHook->m_original);
    auto tile = adjacent.lock();
    auto dragged = controller->target();
    if (dragged && tiledDrag.lock() == dragged) {
        if (!controller->draggingTiled()) {
            keepTiledDuringPickup = dragged;
            nativeMove(controller, point);
            keepTiledDuringPickup.reset();
        }
        if (controller->draggingTiled() && !dragged->floating())
            moveAmongTiles(dragged, point);
        return;
    }
    if (!tile || !dragged || tile->floating() || tile->space() != dragged->space() || !controller->draggingTiled()) {
        centeredTarget.reset();
        nativeMove(controller, point);
        return;
    }
    const double left = std::min(original.x, neighbor.x);
    const double top = std::min(original.y, neighbor.y);
    const double right = std::max(original.x + original.w, neighbor.x + neighbor.w);
    const double bottom = std::max(original.y + original.h, neighbor.y + neighbor.h);
    const CBox& hover = swapped ? original : neighbor;
    const double x = (point.x - hover.x) / hover.w;
    const double y = (point.y - hover.y) / hover.h;
    const bool sideBySide = std::abs(original.x - neighbor.x) > std::abs(original.y - neighbor.y);
    const bool overTile = hover.containsPoint(point);
    const double verticalBand = topBottomInsertionBand(hover.h);
    const bool verticalDrop = overTile && sideBySide &&
        (y < verticalBand || y > 1 - verticalBand);
    const bool horizontalDrop = overTile && !sideBySide &&
        (x < LEFT_RIGHT_INSERTION_BAND || x > 1 - LEFT_RIGHT_INSERTION_BAND);
    CBox box;
    Vector2D draggedSize;
    if (verticalDrop) {
        const double height = (bottom - top) / 2;
        box = {left, y < .5 ? top + height : top, right - left, height};
        draggedSize = box.size();
    } else if (horizontalDrop) {
        const double width = (right - left) / 2;
        box = {x < .5 ? left + width : left, top, width, bottom - top};
        draggedSize = box.size();
    } else {
        const bool startedFirst = sideBySide ? original.x < neighbor.x : original.y < neighbor.y;
        const bool movingForward = startedFirst != swapped;
        const double progress = sideBySide ? x : y;
        if (overTile && (movingForward ? progress >= .5 : progress <= .5))
            swapped = !swapped;
        box = swapped ? original : neighbor;
        draggedSize = swapped ? neighbor.size() : original.size();
    }
    if (!verticalDrop && !horizontalDrop && (original.containsPoint(point) || neighbor.containsPoint(point)))
        swapOnDrop = swapped;
    else
        swapOnDrop.reset();
    if (tile->position() != box) {
        tile->damageEntire();
        tile->setPositionGlobal(box);
        tile->damageEntire();
        preview = true;
    }
    const CBox draggedBox{point.x - draggedSize.x / 2,
                          point.y - draggedSize.y / 2, draggedSize.x, draggedSize.y};
    if (dragged->position() != draggedBox) {
        dragged->damageEntire();
        dragged->setPositionGlobal(draggedBox);
        centeredTarget = dragged;
        centerDraggedWindow();
        dragged->damageEntire();
    }
}

bool end(Controller* controller) {
    centeredTarget.reset();
    auto tile = adjacent.lock();
    auto dragged = controller->target();
    if (dragged && tiledDrag.lock() == dragged) {
        tiledDrag.reset();
        const auto drop = std::exchange(insertion, std::nullopt);
        pendingInsertionBox.reset();
        if (controller->draggingTiled() && dragged->space())
            dragged->space()->recalculate();
        const bool result = reinterpret_cast<bool (*)(Controller*)>(endHook->m_original)(controller);
        if (result && drop)
            commitInsertion(dragged, drop->target.lock(), drop->edge);
        return result;
    }
    const auto swap = std::exchange(swapOnDrop, std::nullopt);
    adjacent.reset();
    if (preview && tile && tile->space())
        tile->space()->recalculate();
    preview = false;
    const bool result = reinterpret_cast<bool (*)(Controller*)>(endHook->m_original)(controller);
    if (swap && tile && dragged && tile->space() && tile->space() == dragged->space() &&
        !tile->floating() && !dragged->floating()) {
        auto space = tile->space();
        const bool sideBySide = std::abs(original.x - neighbor.x) > std::abs(original.y - neighbor.y);
        const auto delta = dragged->position().pos() - tile->position().pos();
        if (sideBySide != (std::abs(delta.x) > std::abs(delta.y))) {
            if (!space->layoutMsg("togglesplit"))
                return result;
        }
        const bool wasFirst = sideBySide ? original.x < neighbor.x : original.y < neighbor.y;
        const bool isFirst = sideBySide ? dragged->position().x < tile->position().x : dragged->position().y < tile->position().y;
        if (isFirst != (wasFirst != *swap))
            space->swap(dragged, tile);
    }
    return result;
}

CFunctionHook* install(HANDLE handle, const char* name, const void* callback,
                       std::string_view owner = "Layout::Supplementary::CDragStateController::") {
    for (const auto& match : HyprlandAPI::findFunctionsByName(handle, name)) {
        if (!match.demangled.starts_with(owner))
            continue;
        auto* hook = HyprlandAPI::createFunctionHook(handle, match.address, callback);
        if (hook && hook->hook())
            return hook;
        break;
    }
    throw std::runtime_error(std::string("Cannot hook ") + name);
}
}

APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }
APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::strcmp(__hyprland_api_get_hash(), __hyprland_api_get_client_hash()) != 0)
        throw std::runtime_error("Hyprland ABI mismatch");
    beginHook = install(handle, "dragBegin", reinterpret_cast<const void*>(begin));
    moveHook = install(handle, "mouseMove", reinterpret_cast<const void*>(move));
    endHook = install(handle, "dragEnd", reinterpret_cast<const void*>(end));
    floatHook = install(handle, "changeFloatingMode", reinterpret_cast<const void*>(changeFloatingMode),
                        "Layout::CLayoutManager::");
    centerListener = Event::bus()->m_events.tick.listen(centerDraggedWindow);
    return {"live-drag", "Experimental tiled drag preview", "local", "0.19"};
}

APICALL EXPORT void PLUGIN_EXIT() { centerListener.reset(); }
