#pragma once

#include "AnimationStateMachine.h"
#include <nlohmann/json.hpp>

AnimationStateMachine ReadAnimationGraph(const nlohmann::json& data);
nlohmann::json WriteAnimationGraph(const AnimationStateMachine& graph);
