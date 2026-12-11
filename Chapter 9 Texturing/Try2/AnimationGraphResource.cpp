#include "AnimationGraphJson.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_set>

const AnimationState* AnimationStateMachine::FindState(int id) const
{
    const auto found = std::find_if(states.begin(), states.end(), [id](const AnimationState& state)
    {
        return state.id == id;
    });
    return found == states.end() ? nullptr : &*found;
}

size_t AnimationStateMachine::FindParameter(std::string_view name) const
{
    for (size_t index = 0; index < parameters.size(); ++index)
    {
        if (parameters[index].name == name)
        {
            return index;
        }
    }
    return parameters.size();
}

void AnimationStateMachine::Validate() const
{
    std::unordered_set<std::string> names;
    for (const auto& parameter : parameters)
    {
        const auto& type = parameter.type;
        const double value = parameter.defaultValue;
        if (parameter.name.empty() || !names.insert(parameter.name).second ||
            (type != "float" && type != "int" && type != "bool" && type != "trigger") ||
            !std::isfinite(value) || (type == "int" && std::trunc(value) != value) ||
            (type == "trigger" && value != 0.0) ||
            (type == "bool" && value != 0.0 && value != 1.0))
        {
            throw std::runtime_error("Invalid animation parameter: " + parameter.name);
        }
    }
    if (!FindState(initial))
    {
        throw std::runtime_error("Choose a valid initial animation state");
    }
    std::unordered_set<int> ids;
    for (const auto& state : states)
    {
        if (state.id <= 0 || !ids.insert(state.id).second || state.name.empty() ||
            !std::isfinite(state.speed) || state.speed < 0.0f ||
            !std::isfinite(state.position.x) || !std::isfinite(state.position.y) ||
            (state.loop && state.lockUntilFinished))
        {
            throw std::runtime_error("Invalid animation state: " + state.name);
        }
        if (!state.blendSpace)
        {
            continue;
        }
        const auto longitudinal = FindParameter(state.longitudinal);
        const auto lateral = FindParameter(state.lateral);
        if (longitudinal == lateral || longitudinal >= parameters.size() || lateral >= parameters.size() ||
            parameters[longitudinal].type != "float" || parameters[lateral].type != "float" || state.points.empty())
        {
            throw std::runtime_error("Blend Space requires two different float axes and at least one point: " + state.name);
        }
        for (size_t index = 0; index < state.points.size(); ++index)
        {
            const auto& point = state.points[index];
            if (!std::isfinite(point.position.x) || !std::isfinite(point.position.y))
            {
                throw std::runtime_error("Invalid blend point: " + state.name);
            }
            for (size_t earlier = 0; earlier < index; ++earlier)
            {
                if (state.points[earlier].position == point.position)
                {
                    throw std::runtime_error("Duplicate blend point: " + state.name);
                }
            }
        }
    }
    for (const auto& edge : transitions)
    {
        if ((edge.from != 0 && !FindState(edge.from)) || !FindState(edge.to) || edge.from == edge.to ||
            !std::isfinite(edge.duration) || edge.duration < 0.0f)
        {
            throw std::runtime_error("Invalid animation transition");
        }
        for (const auto& condition : edge.conditions)
        {
            const auto parameter = FindParameter(condition.parameter);
            const auto& operation = condition.operation;
            if (parameter == parameters.size() || !std::isfinite(condition.value) ||
                (operation != "==" && operation != "!=" && operation != "<" && operation != "<=" &&
                    operation != ">" && operation != ">="))
            {
                throw std::runtime_error("Invalid condition for " + condition.parameter);
            }
            if (parameters[parameter].type == "trigger" && (operation != "==" || condition.value != 1.0))
            {
                throw std::runtime_error("Trigger conditions must be '== 1': " + condition.parameter);
            }
        }
    }
}

std::vector<float> AnimationBlendWeights(const std::vector<AnimationBlendPoint>& points, glm::vec2 position)
{
    std::vector<float> weights(points.size());
    if (points.empty())
    {
        return weights;
    }
    glm::vec2 minimum = points.front().position;
    glm::vec2 maximum = minimum;
    for (const auto& point : points)
    {
        minimum = glm::min(minimum, point.position);
        maximum = glm::max(maximum, point.position);
    }
    // Outside the rectangle evaluate the nearest rectangle coordinate. Inverse squared
    // distance is continuous, interpolates the authored points and works with any layout.
    const glm::dvec2 clamped = glm::clamp(position, minimum, maximum);
    std::vector<double> distances(points.size());
    double nearest = (std::numeric_limits<double>::max)();
    for (size_t index = 0; index < points.size(); ++index)
    {
        const glm::dvec2 difference = clamped - glm::dvec2(points[index].position);
        distances[index] = glm::dot(difference, difference);
        if (distances[index] == 0.0)
        {
            weights[index] = 1.0f;
            return weights;
        }
        nearest = (std::min)(nearest, distances[index]);
    }
    double sum = 0.0;
    for (const double distance : distances)
    {
        sum += nearest / distance;
    }
    for (size_t index = 0; index < points.size(); ++index)
    {
        weights[index] = static_cast<float>((nearest / distances[index]) / sum);
    }
    return weights;
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimationParameter, name, type, defaultValue)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimationCondition, parameter, operation, value)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimationTransition, from, to, priority, duration, onFinished, conditions)

namespace
{
    using nlohmann::json;

    glm::vec2 ReadPoint(const json& value)
    {
        return {value.at(0).get<float>(), value.at(1).get<float>()};
    }
}

AnimationStateMachine ReadAnimationGraph(const nlohmann::json& data)
{
    AnimationStateMachine graph;
    graph.name = data.value("name", graph.name);
    graph.initial = data.at("initial").get<int>();
    graph.requiredBones = data.value("requiredBones", std::vector<std::string>{});
    graph.parameters = data.value("parameters", std::vector<AnimationParameter>{});
    graph.transitions = data.value("transitions", std::vector<AnimationTransition>{});
    for (const auto& value : data.at("states"))
    {
        AnimationState state;
        state.id = value.at("id").get<int>();
        state.name = value.at("name").get<std::string>();
        state.clip = value.value("clip", state.clip);
        state.blendSpace = value.value("blendSpace", state.blendSpace);
        state.loop = value.value("loop", state.loop);
        state.lockUntilFinished = value.value("lockUntilFinished", state.lockUntilFinished);
        state.speed = value.value("speed", state.speed);
        state.position = ReadPoint(value.value("position", json::array({0, 0})));
        state.longitudinal = value.value("longitudinal", state.longitudinal);
        state.lateral = value.value("lateral", state.lateral);
        state.phaseGroup = value.value("phaseGroup", state.phaseGroup);
        for (const auto& point : value.value("points", json::array()))
        {
            state.points.push_back({ReadPoint(point.at("position")), point.at("clip").get<std::string>()});
        }
        graph.states.push_back(std::move(state));
    }
    graph.Validate();
    return graph;
}

nlohmann::json WriteAnimationGraph(const AnimationStateMachine& graph)
{
    graph.Validate();
    json data = {
        {"name", graph.name},
        {"initial", graph.initial},
        {"requiredBones", graph.requiredBones},
        {"parameters", graph.parameters},
        {"transitions", graph.transitions},
        {"states", json::array()}
    };
    for (const auto& state : graph.states)
    {
        json points = json::array();
        for (const auto& point : state.points)
        {
            points.push_back({{"position", {point.position.x, point.position.y}}, {"clip", point.clip}});
        }
        data["states"].push_back({
            {"id", state.id}, {"name", state.name}, {"clip", state.clip},
            {"blendSpace", state.blendSpace}, {"loop", state.loop}, {"speed", state.speed},
            {"lockUntilFinished", state.lockUntilFinished},
            {"position", {state.position.x, state.position.y}}, {"longitudinal", state.longitudinal},
            {"lateral", state.lateral}, {"phaseGroup", state.phaseGroup}, {"points", std::move(points)}
        });
    }
    return data;
}
