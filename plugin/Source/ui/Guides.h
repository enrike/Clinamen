// Clinamen — the guides of the field: semitones, ruler, lines of the grid, numbered references and names of the axes (guide §3, "Pitch grid").
// From `gridLayer` in web/index.html. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <JuceHeader.h>
#include "../dsp/Engine.h"

namespace clinamen
{

/** Ink for a light or a dark field. */
void paintGuides (juce::Graphics&, float width, float height, const EngineParams&, bool dark);

} // namespace clinamen
