#pragma once

#include <string>
#include <string_view>

struct EditorContext;
class D3DRenderAdapter;

void Editor_DrawAssetThumbnail(EditorContext& context, const std::string& reference, std::string_view type, float size = 64.0f);
void Editor_RenderThumbnails(EditorContext& context, D3DRenderAdapter& renderer);
