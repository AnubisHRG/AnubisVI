#pragma once

#include "ol/ol.hpp"

extern const ol::Page gameModsPage;
extern const ol::Feature gameModsFeature;

/* The frame-rate choice of the VI-Patches section, and what it needs to be known. */
inline constexpr const ol::OffsetId *fpsNeeds =
    ol::needs<menu::addresses::fpsVar, menu::addresses::fpsFrameTarget, menu::addresses::fpsFloatA,
              menu::addresses::fpsFloatB, menu::addresses::fpsFrameLock>;
