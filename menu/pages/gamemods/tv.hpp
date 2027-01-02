#pragma once

#include "ol/ol.hpp"

extern const ol::Page tvPage;

/* The Custom TV switch, kept in settings.ini as gamemods_tv. */
extern bool tvCustom;

/* What the television needs to be known. The lock functions and the image factory are the base's own. */
inline constexpr const ol::OffsetId *tvNeeds = ol::needs<
    menu::addresses::tvLock, menu::addresses::tvClipCount, menu::addresses::tvClipRecords,
    menu::addresses::tvBuiltinClips, menu::addresses::tvScreenCount, menu::addresses::tvScreens,
    menu::addresses::tvChannelCount, menu::addresses::tvChannels, menu::addresses::tvTextureVtable,
    menu::addresses::tvViewVtable, menu::addresses::tvImageVtable, menu::addresses::tvViewCreate,
    menu::addresses::tvMovieCount, menu::addresses::tvMovieRecords, ol::addresses::tvMovieTable,
    ol::addresses::tvMovieFill, ol::addresses::tvMovieNext, ol::addresses::tvAudioPool,
    ol::addresses::tvAudioCount, ol::addresses::tvAudioStride, ol::addresses::tvAudioBitmap,
    ol::addresses::tvAudioTypes, ol::addresses::lockEnter, ol::addresses::lockLeave,
    ol::addresses::gfxCreateImage>;

/* Folded into the Game Mods feature: see gamemods.cpp. */
/* My Music takes the hidden station: forget the television's hold without tuning away. */
void tvHandOverStation();
void tvInit();
void tvFrame();
void tvStop();

/* On the render thread, for the hidden loader that asks for the picture of our own. */
void tvRender();
void tvHudGone();
void tvLeaveHud();
