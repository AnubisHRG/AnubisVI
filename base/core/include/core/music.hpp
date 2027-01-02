#pragma once

#include "ol/music.hpp"
#include "ol/tv.hpp"

namespace ol {

/* Puts the music in the place of what a sound of the game made, if it is one to replace. */
void playMusicInto(uintptr_t sound);

/* For a new start of the core. */
void resetMusic();

/* Points every television movie sound with one of these rings at our table copy; an empty
 * list restores them all and frees the radio route at once. */
bool setTvMovieAudioRings(List<const uintptr_t> rings);
[[nodiscard]] Tv::AudioDiag tvMovieAudioDiag();

/* Gives the station back to the game. */
void stopMusic();

} // namespace ol
