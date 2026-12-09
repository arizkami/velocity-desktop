#include "ui/layout.h"
#include <cmath>

namespace ui {

Node& Node::add(Node& child) {
    YGNodeInsertChild(yg, child.yg, YGNodeGetChildCount(yg));
    kids.push_back(&child);
    return *this;
}

Node& Layout::box() {
    nodes_.emplace_back();
    Node& n = nodes_.back();
    n.yg = YGNodeNew();
    n.owner = this;
    YGNodeSetContext(n.yg, &n);
    return n;
}

static YGSize measureLabel(YGNodeConstRef yn, float w, YGMeasureMode wm, float h, YGMeasureMode hm) {
    Node* n = static_cast<Node*>(YGNodeGetContext(yn));
    text::TextSystem& ts = n->owner->text();
    float tw = std::ceil(ts.measure(n->font, n->fontSize, n->label));
    float th = std::ceil(ts.lineHeight(n->font, n->fontSize));
    if (wm == YGMeasureModeExactly) tw = w;
    else if (wm == YGMeasureModeAtMost) tw = std::min(tw, w);
    if (hm == YGMeasureModeExactly) th = h;
    else if (hm == YGMeasureModeAtMost) th = std::min(th, h);
    return {tw, th};
}

Node& Layout::label(std::string s, text::Font f, float size, Color c, int alignText) {
    Node& n = box();
    n.isLabel = true;
    n.label = std::move(s);
    n.font = f;
    n.fontSize = size;
    n.color = c;
    n.alignText = alignText;
    YGNodeSetMeasureFunc(n.yg, measureLabel);
    return n;
}

void Layout::compute(Node& root, float availW, float availH, float originX, float originY) {
    YGNodeCalculateLayout(root.yg, availW, availH, YGDirectionLTR);
    place(root, originX, originY);
}

void Layout::place(Node& n, float px, float py) {
    n.frame = {px + YGNodeLayoutGetLeft(n.yg), py + YGNodeLayoutGetTop(n.yg),
               YGNodeLayoutGetWidth(n.yg), YGNodeLayoutGetHeight(n.yg)};
    for (Node* k : n.kids) place(*k, n.frame.x, n.frame.y);
}

void Layout::paint(gfx::Renderer& r, Node& n, std::vector<Hit>* hits) {
    if (n.paint) n.paint(n.frame);
    if (n.isLabel && !n.label.empty()) {
        std::string s = ts_.ellipsize(n.font, n.fontSize, n.label, n.frame.w + 0.5f);
        ts_.drawIn(r, n.font, n.fontSize, n.frame, s, n.color, n.alignText);
    }
    if (hits && !n.hitId.empty()) {
        Rect hr = hitClip_.empty() ? n.frame : n.frame.intersect(hitClip_.back());
        if (hr.w > 0 && hr.h > 0) hits->push_back({n.hitId, hr});
    }
    if (n.clipChildren) {
        r.pushClip(n.frame);
        hitClip_.push_back(hitClip_.empty() ? n.frame : n.frame.intersect(hitClip_.back()));
    }
    for (Node* k : n.kids) paint(r, *k, hits);
    if (n.clipChildren) {
        r.popClip();
        hitClip_.pop_back();
    }
    if (n.paintAfter) n.paintAfter(n.frame);
}

void Layout::reset() {
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) YGNodeFree(it->yg);
    nodes_.clear();
}

} // namespace ui
