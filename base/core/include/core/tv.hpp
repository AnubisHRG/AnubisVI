#pragma once

namespace ol {

/* Forgets the television picture of our own, as at a fresh start. It is left in the game, unfreed. */
void resetTv();

/* Stops a playing movie, when a song is about to take its sound. */
void stopTvPlay();

/* The television picture of our own, for its URL in the image hook; nullptr when it is not wanted,
 * or could not be made. Once Ready the same image is given again; while Extracting the image that
 * was made is given again, and its picture is looked for on the render thread. */
void *createTvImage();

} // namespace ol
