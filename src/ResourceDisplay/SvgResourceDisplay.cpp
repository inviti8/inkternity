#include "SvgResourceDisplay.hpp"
#include "../MainProgram.hpp"
#include <Helpers/Logger.hpp>
#include <include/core/SkStream.h>
#include <modules/svg/include/SkSVGRenderContext.h>

bool SvgResourceDisplay::update_draw() const {
    return mustUpdateDraw;
}

void SvgResourceDisplay::update(World& w) {
    mustUpdateDraw = false;
}

// SVG can arrive from collab peers and shared canvas files. Cap what is
// handed to the XML parser.
static constexpr size_t MAX_SVG_BYTES = 8u * 1024u * 1024u;

bool SvgResourceDisplay::is_supported(const std::string& data) {
    if(data.empty() || data.size() > MAX_SVG_BYTES)
        return false;
    SkMemoryStream strm(data.c_str(), data.size());
    return SkSVGDOM::Builder().make(strm) != nullptr;
}

bool SvgResourceDisplay::load(ResourceManager& rMan, const std::string& fileName, const std::shared_ptr<std::string>& fileData) {
    if(fileData->size() > MAX_SVG_BYTES) {
        Logger::get().log("INFO", "[SvgResourceDisplay::load] " + fileName + " is larger than the SVG size limit; not parsing it");
        return false;
    }
    SkMemoryStream strm(fileData->c_str(), fileData->size());
    svgDom = SkSVGDOM::Builder().make(strm);

    mustUpdateDraw = true;

    if(!svgDom)
        return false;

    svgRootSize = svgDom->containerSize();

    if(svgRootSize.width() == 0 || svgRootSize.height() == 0) {
        svgDom->setContainerSize({1000, 1000});
        svgRootSize = svgDom->containerSize();
    }

    if(svgRootSize.width() == 0 || svgRootSize.height() == 0)
        return false;

    return true;
}

void SvgResourceDisplay::draw(SkCanvas* canvas, const DrawData& drawData, const SkRect& imRect) {
    canvas->save();
    canvas->clipRect(imRect);
    canvas->translate(imRect.x(), imRect.y());
    canvas->scale(imRect.width() / svgRootSize.width(), imRect.height() / svgRootSize.height());
    svgDom->render(canvas);
    canvas->restore();
}

Vector2f SvgResourceDisplay::get_dimensions() const {
    return {svgRootSize.width(), svgRootSize.height()};
}

float SvgResourceDisplay::get_dimension_scale() const {
    return 0.3f;
}

ResourceDisplay::Type SvgResourceDisplay::get_type() const {
    return ResourceDisplay::Type::SVG;
}
