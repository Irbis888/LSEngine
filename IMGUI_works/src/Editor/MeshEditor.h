#pragma once

#include <string>

struct EditorContext;
#include <entt/entity/fwd.hpp>

void Editor_RequestMeshAssignment(EditorContext& context, entt::entity entity, const std::string& reference);
void Editor_DrawMeshComponent(EditorContext& context, entt::entity entity);

void Editor_OpenMesh(EditorContext& context, const std::string& reference);
void Editor_DrawMeshViewer(EditorContext& context);
void Editor_PumpMeshAssignments(EditorContext& context);
void Editor_RefreshResources(EditorContext& context);
