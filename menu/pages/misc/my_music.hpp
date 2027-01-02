#pragma once

#include "misc/radio.hpp"

/* My music: songs from folders on the console, on radio stations of their own */
extern const ol::Page myMusicPage;
extern bool myMusicShuffle;
extern char myMusicStation[64]; /* the name of the folder that the player chose */

inline constexpr auto myMusicNeeds =
    ol::listOf<radioNeeds, ol::musicNeeds, menu::natives::radioSongTitle, menu::natives::radioSongArtist>;

/* Goes on with the next song. Call it in every frame. */
void updateMyMusic();

/* Whether My Music owns a station now (the television must not take it back). */
bool myMusicIsOn();

/* Stops My Music and frees its stations at once, for television playback. */
void myMusicGiveUpForTv();

/* Takes the stations off the radio wheel. Returns whether that is done, so call it until then. */
bool stopMyMusic();
