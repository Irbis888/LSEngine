#pragma once

#include <imgui.h>

enum class AssetBrowserKind
{
    Folder,
    Material,
    StaticMesh,
    ModelSource,
    Texture,
    Scene,
    Prefab,
    AnimationGraph,
    ParticleEffect,
    Script,
    BrokenResource
};

inline void Editor_DrawAssetBrowserIcon(AssetBrowserKind kind, ImVec2 origin, float size)
{
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    const float scale = size / 24.0f;
    const float stroke = 1.6f * scale;
    const auto point = [&](float x, float y)
    {
        return ImVec2(origin.x + scale * x, origin.y + scale * y);
    };
    const auto line = [&](float fromX, float fromY, float toX, float toY, ImU32 color)
    {
        draw.AddLine(point(fromX, fromY), point(toX, toY), color, stroke);
    };

    switch (kind)
    {
    case AssetBrowserKind::Folder:
    {
        const ImU32 color = IM_COL32(238, 189, 103, 255);
        const ImVec2 outline[] = { point(2, 20), point(2, 5), point(10, 5), point(12, 8), point(22, 8), point(22, 20) };
        draw.AddConcavePolyFilled(outline, IM_ARRAYSIZE(outline), IM_COL32(238, 189, 103, 45));
        draw.AddPolyline(outline, IM_ARRAYSIZE(outline), color, stroke, ImDrawFlags_Closed);
        line(2, 11, 22, 11, color);
        break;
    }
    case AssetBrowserKind::Material:
    {
        const ImU32 color = IM_COL32(236, 150, 206, 255);
        draw.AddCircleFilled(point(12, 12), 9.0f * scale, IM_COL32(236, 150, 206, 45));
        draw.AddCircle(point(12, 12), 9.0f * scale, color, 0, stroke);
        draw.AddEllipse(point(12, 12), ImVec2(4.0f * scale, 9.0f * scale), color, 0.65f, 0, stroke);
        draw.AddCircleFilled(point(8, 7), 1.5f * scale, color);
        break;
    }
    case AssetBrowserKind::StaticMesh:
    case AssetBrowserKind::ModelSource:
    {
        const ImU32 color = kind == AssetBrowserKind::StaticMesh ? IM_COL32(126, 177, 250, 255) : IM_COL32(156, 176, 205, 255);
        const ImVec2 outline[] = { point(12, 2), point(21, 7), point(21, 17), point(12, 22), point(3, 17), point(3, 7) };
        if (kind == AssetBrowserKind::StaticMesh)
        {
            draw.AddConvexPolyFilled(outline, IM_ARRAYSIZE(outline), IM_COL32(126, 177, 250, 45));
        }
        draw.AddPolyline(outline, IM_ARRAYSIZE(outline), color, stroke, ImDrawFlags_Closed);
        line(3, 7, 12, 12, color);
        line(21, 7, 12, 12, color);
        line(12, 12, 12, 22, color);
        break;
    }
    case AssetBrowserKind::Texture:
    {
        const ImU32 color = IM_COL32(132, 210, 161, 255);
        draw.AddRect(point(3, 4), point(21, 20), color, 2.0f * scale, stroke);
        draw.AddCircleFilled(point(16, 8.5f), 1.5f * scale, color);
        const ImVec2 ridge[] = { point(3, 16), point(9, 10), point(15, 17), point(18, 14), point(21, 17) };
        draw.AddPolyline(ridge, IM_ARRAYSIZE(ridge), color, stroke);
        break;
    }
    case AssetBrowserKind::Scene:
    {
        const ImU32 color = IM_COL32(112, 211, 216, 255);
        draw.AddRect(point(2, 4), point(22, 20), color, 2.0f * scale, stroke);
        line(2, 9, 22, 9, color);
        line(7, 4, 10, 9, color);
        line(14, 4, 17, 9, color);
        draw.AddTriangleFilled(point(10, 11), point(15, 14.5f), point(10, 18), color);
        break;
    }
    case AssetBrowserKind::Prefab:
    case AssetBrowserKind::ParticleEffect:
    {
        const ImU32 color = IM_COL32(91, 220, 199, 255);
        draw.AddCircleFilled(point(8, 15), 3.5f * scale, color);
        draw.AddCircleFilled(point(15, 8), 2.5f * scale, color);
        draw.AddCircleFilled(point(18, 16), 1.5f * scale, color);
        break;
    }
    case AssetBrowserKind::AnimationGraph:
    {
        const ImU32 color = kind == AssetBrowserKind::Prefab ? IM_COL32(181, 153, 247, 255) : IM_COL32(108, 222, 169, 255);
        draw.AddRect(point(8, 3), point(16, 9), color, 1.5f * scale, stroke);
        draw.AddRect(point(3, 16), point(10, 22), color, 1.5f * scale, stroke);
        draw.AddRect(point(14, 16), point(21, 22), color, 1.5f * scale, stroke);
        line(12, 9, 12, 13, color);
        line(6.5f, 13, 17.5f, 13, color);
        line(6.5f, 13, 6.5f, 16, color);
        line(17.5f, 13, 17.5f, 16, color);
        break;
    }
    case AssetBrowserKind::Script:
    {
        const ImU32 color = IM_COL32(230, 205, 120, 255);
        const ImVec2 leftBracket[] = { point(7, 7), point(2, 12), point(7, 17) };
        const ImVec2 rightBracket[] = { point(17, 7), point(22, 12), point(17, 17) };
        draw.AddPolyline(leftBracket, IM_ARRAYSIZE(leftBracket), color, stroke);
        draw.AddPolyline(rightBracket, IM_ARRAYSIZE(rightBracket), color, stroke);
        line(14, 5, 10, 19, color);
        break;
    }
    case AssetBrowserKind::BrokenResource:
    {
        const ImU32 color = IM_COL32(249, 150, 111, 255);
        draw.AddTriangle(point(12, 3), point(22, 20), point(2, 20), color, stroke);
        line(12, 9, 12, 14, color);
        draw.AddCircleFilled(point(12, 17), scale, color);
        break;
    }
    }
}
