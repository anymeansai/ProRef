#include "Monitor.h"

#include <algorithm>
#include <cmath>

namespace proref::engine
{
namespace
{
    void matrixFor (MonitorMode mode, float* m) noexcept
    {
        switch (mode)
        {
            case MonitorMode::left:   m[0] = 1.0f;  m[1] = 0.0f;  m[2] = 1.0f;  m[3] = 0.0f;  break;
            case MonitorMode::right:  m[0] = 0.0f;  m[1] = 1.0f;  m[2] = 0.0f;  m[3] = 1.0f;  break;
            case MonitorMode::mid:    m[0] = 0.5f;  m[1] = 0.5f;  m[2] = 0.5f;  m[3] = 0.5f;  break;
            case MonitorMode::side:   m[0] = 0.5f;  m[1] = -0.5f; m[2] = 0.5f;  m[3] = -0.5f; break;
            case MonitorMode::stereo:
            default:                  m[0] = 1.0f;  m[1] = 0.0f;  m[2] = 0.0f;  m[3] = 1.0f;  break;
        }
    }
}

void Monitor::prepare (double sampleRate) noexcept
{
    mixStep = static_cast<float> (1.0 / (switchSeconds * sampleRate));
    gainSamples = std::max (1, static_cast<int> (std::lround (gainSeconds * sampleRate)));
    matrixStep = static_cast<float> (1.0 / (modeSeconds * sampleRate));

    mix = 0.0f;
    gain = gainTarget;
    gainStep = 0.0f;
    matrixFor (targetMode, matrixTarget);
    std::copy (matrixTarget, matrixTarget + 4, matrix);
    matrixMoving = false;
    heard.store (false, std::memory_order_release);
}

void Monitor::process (float* left, float* right, const float* referenceLeft, const float* referenceRight,
                       int numSamples, bool wantB, float gainDb, MonitorMode mode) noexcept
{
    // B's gain follows what is asked only while none of B is heard.
    if (mix <= 0.0f && std::isfinite (gainDb) && std::abs (gainDb - gainTargetDb) > 1.0e-4f)
    {
        gainTargetDb = gainDb;
        gainTarget = std::pow (10.0f, gainDb / 20.0f);
        gainStep = (gainTarget - gain) / static_cast<float> (gainSamples);
    }

    if (mode != targetMode)
    {
        targetMode = mode;
        matrixFor (mode, matrixTarget);
        matrixMoving = true;
    }

    const auto mixTarget = wantB ? 1.0f : 0.0f;
    const auto gainMoving = gain < gainTarget || gain > gainTarget;

    // Once it has stopped moving the matrix is its target exactly, so in stereo it is the identity.
    const auto identity = ! matrixMoving && targetMode == MonitorMode::stereo;

    if (mix <= 0.0f && ! wantB && identity)
    {
        // A alone, in stereo: untouched. Only B's gain may still be settling, unheard.
        if (gainMoving)
        {
            const auto steps = static_cast<float> (numSamples);
            gain = gainStep > 0.0f ? std::min (gainTarget, gain + gainStep * steps) : std::max (gainTarget, gain + gainStep * steps);
        }

        appliedGainDb.store (gainTargetDb, std::memory_order_release);
        heard.store (false, std::memory_order_release);
        return;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        if (mix < mixTarget)
            mix = std::min (mixTarget, mix + mixStep);
        else if (mix > mixTarget)
            mix = std::max (mixTarget, mix - mixStep);

        if (gain < gainTarget)
            gain = gainStep > 0.0f ? std::min (gainTarget, gain + gainStep) : gainTarget;
        else if (gain > gainTarget)
            gain = gainStep < 0.0f ? std::max (gainTarget, gain + gainStep) : gainTarget;

        auto l = left[i], r = right[i];

        if (mix > 0.0f)
        {
            const auto b = mix * gain;
            const auto a = 1.0f - mix;
            l = a * l + (referenceLeft != nullptr ? b * referenceLeft[i] : 0.0f);
            r = a * r + (referenceRight != nullptr ? b * referenceRight[i] : 0.0f);
        }

        if (matrixMoving)
        {
            auto stillMoving = false;

            for (int k = 0; k < 4; ++k)
            {
                if (matrix[k] < matrixTarget[k])
                    matrix[k] = std::min (matrixTarget[k], matrix[k] + matrixStep);
                else if (matrix[k] > matrixTarget[k])
                    matrix[k] = std::max (matrixTarget[k], matrix[k] - matrixStep);

                stillMoving = stillMoving || matrix[k] < matrixTarget[k] || matrix[k] > matrixTarget[k];
            }

            matrixMoving = stillMoving;
        }

        left[i] = matrix[0] * l + matrix[1] * r;
        right[i] = matrix[2] * l + matrix[3] * r;
    }

    appliedGainDb.store (gainTargetDb, std::memory_order_release);
    heard.store (mix > 0.0f, std::memory_order_release);
}

} // namespace proref::engine
