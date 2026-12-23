#pragma once
#include <Commons.h>
#include "ResourceManager.h"
#include "World.h"
#include <functional>


class CameraControllerSystem : public ISystem
{
public:
	// While isPlaying() is true, the free camera moves only with the left mouse
	// button held, so gameplay keys (WASD) reach the scripts alone.
    explicit CameraControllerSystem(std::function<bool()> isPlaying = {}, std::function<bool()> isLocked = {})
        : mIsPlaying(std::move(isPlaying)), mIsLocked(std::move(isLocked))
    {
    }
	void Update(entt::registry& reg, const FrameContext& context) override;

private:
	std::function<bool()> mIsPlaying;
    std::function<bool()> mIsLocked;
	float mMoveSpeed = 20.0f;
	float mFastMultiplier = 4.0f;
	float mSlowMultiplier = 0.5f;
	float mMouseSensitivity = 0.007f;
	float mMinPitch = -1.5f;
	float mMaxPitch = 1.5f;
};

