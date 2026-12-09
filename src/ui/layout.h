#pragma once
#include "gfx/renderer.h"
#include "text/text.h"
#include <deque>
#include <functional>
#include <string>
#include <vector>
#include <yoga/Yoga.h>

namespace ui {

class Layout;

struct Hit {
    std::string id;
    Rect rect;
};

// Thin fluent wrapper around a Yoga node. Nodes live in a per-frame arena
// owned by Layout; the UI is rebuilt and laid out every frame
// (immediate-mode style), which keeps widget state trivial.
class Node {
public:
    using Paint = std::function<void(const Rect&)>;

    Node& row()                       { YGNodeStyleSetFlexDirection(yg, YGFlexDirectionRow); return *this; }
    Node& column()                    { YGNodeStyleSetFlexDirection(yg, YGFlexDirectionColumn); return *this; }
    Node& w(float v)                  { YGNodeStyleSetWidth(yg, v); return *this; }
    Node& h(float v)                  { YGNodeStyleSetHeight(yg, v); return *this; }
    Node& size(float a, float b)      { return w(a).h(b); }
    Node& wPct(float v)               { YGNodeStyleSetWidthPercent(yg, v); return *this; }
    Node& hPct(float v)               { YGNodeStyleSetHeightPercent(yg, v); return *this; }
    Node& minW(float v)               { YGNodeStyleSetMinWidth(yg, v); return *this; }
    Node& maxW(float v)               { YGNodeStyleSetMaxWidth(yg, v); return *this; }
    Node& grow(float v = 1)           { YGNodeStyleSetFlexGrow(yg, v); return *this; }
    Node& shrink(float v)             { YGNodeStyleSetFlexShrink(yg, v); return *this; }
    Node& wrap()                      { YGNodeStyleSetFlexWrap(yg, YGWrapWrap); return *this; }
    Node& pad(float v)                { YGNodeStyleSetPadding(yg, YGEdgeAll, v); return *this; }
    Node& pad(float hz, float vt)     { YGNodeStyleSetPadding(yg, YGEdgeHorizontal, hz); YGNodeStyleSetPadding(yg, YGEdgeVertical, vt); return *this; }
    Node& padEdge(YGEdge e, float v)  { YGNodeStyleSetPadding(yg, e, v); return *this; }
    Node& margin(YGEdge e, float v)   { YGNodeStyleSetMargin(yg, e, v); return *this; }
    Node& gap(float v)                { YGNodeStyleSetGap(yg, YGGutterAll, v); return *this; }
    Node& gap(float col, float r)     { YGNodeStyleSetGap(yg, YGGutterColumn, col); YGNodeStyleSetGap(yg, YGGutterRow, r); return *this; }
    Node& align(YGAlign a)            { YGNodeStyleSetAlignItems(yg, a); return *this; }
    Node& alignSelf(YGAlign a)        { YGNodeStyleSetAlignSelf(yg, a); return *this; }
    Node& alignContent(YGAlign a)     { YGNodeStyleSetAlignContent(yg, a); return *this; }
    Node& justify(YGJustify j)        { YGNodeStyleSetJustifyContent(yg, j); return *this; }
    Node& center()                    { return align(YGAlignCenter).justify(YGJustifyCenter); }
    Node& absolute(float x, float y)  {
        YGNodeStyleSetPositionType(yg, YGPositionTypeAbsolute);
        YGNodeStyleSetPosition(yg, YGEdgeLeft, x);
        YGNodeStyleSetPosition(yg, YGEdgeTop, y);
        return *this;
    }
    Node& relative(float dx, float dy) {
        YGNodeStyleSetPosition(yg, YGEdgeLeft, dx);
        YGNodeStyleSetPosition(yg, YGEdgeTop, dy);
        return *this;
    }
    Node& add(Node& child);
    Node& onPaint(Paint p)            { paint = std::move(p); return *this; }
    Node& onPaintAfter(Paint p)       { paintAfter = std::move(p); return *this; }
    Node& hit(std::string id)         { hitId = std::move(id); return *this; }
    Node& clip()                      { clipChildren = true; return *this; }

    YGNodeRef yg = nullptr;
    std::vector<Node*> kids;
    Paint paint, paintAfter;
    std::string hitId;
    bool clipChildren = false;
    Rect frame;                       // absolute, filled by Layout::compute

    // label data
    bool isLabel = false;
    std::string label;
    text::Font font = text::Regular;
    float fontSize = 13;
    Color color;
    int alignText = 0;
    Layout* owner = nullptr;
};

class Layout {
public:
    explicit Layout(text::TextSystem& ts) : ts_(ts) {}
    ~Layout() { reset(); }

    Node& box();
    Node& label(std::string s, text::Font f, float size, Color c, int alignText = 0);
    Node& spacer() { return box().grow(1); }

    void compute(Node& root, float availW, float availH, float originX = 0, float originY = 0);
    void paint(gfx::Renderer& r, Node& root, std::vector<Hit>* hits = nullptr);
    void reset();
    text::TextSystem& text() { return ts_; }

private:
    void place(Node& n, float px, float py);
    text::TextSystem& ts_;
    std::deque<Node> nodes_;
    std::vector<Rect> hitClip_;
};

} // namespace ui
