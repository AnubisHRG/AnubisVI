# FFmpeg for the TV movie player

The television plays movies and sound files with a minimal FFmpeg: libavcodec,
libavformat, libavutil, libswscale and libswresample, with the h264 picture decoder;
aac, flac, mp3, ac3, eac3, vorbis, opus and pcm_* sound decoders; the mov (MP4/M4A),
matroska (MKV), mpegts (HLS channels), wav, flac, mp3 and ogg demuxers; and the file
protocol. That covers MP4/MKV/MOV movies with H.264 picture and most sound tracks
they carry, plus WAV/FLAC/MP3/M4A/Ogg/Opus sound-only files over the still picture.

HEVC, AV1 and VP9 picture are deliberately not in: each is roughly 0.7–1.5 MB more
decoder in the payload and, decoded in software beside the game, several times the
CPU of H.264 at the same size — 1080p HEVC/AV1 would likely stutter on the TV's
640×360 downscale. Adding one is a configure line plus that cost; convert such
movies to H.264 meanwhile (they answer Unsupported, e=3). DTS sound is likewise
left out; an MKV with another sound track plays that track instead.
There is no small permissive H.264 decoder that takes the High profile real
movies and channels use, which is why this is FFmpeg and not a single-file
decoder like the audio ones beside it.

## Building it

In WSL, from the AnubisVI folder, one command:

```sh
bash base/third_party/ffmpeg/build-ffmpeg.sh
```

It downloads the pinned FFmpeg 7.1 release from ffmpeg.org, checks its sha256
(`40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6`),
cross-builds with the payload SDK's prospero-clang
(`PS5_PAYLOAD_SDK`, default `/opt/ps-payload-sdk/ps5`), and installs static
libraries into `base/third_party/ffmpeg-prebuilt/ps5/`. It warns if nasm is
missing — without it the build still works but decoding is slower;
`sudo apt install nasm` and run it again.

Then rebuild the payload as usual. The loader Makefile links the libraries when
they are there and defines `OL_TV_FFMPEG`; without them the payload builds
exactly as before and choosing a movie answers Unsupported, e=1, in the TV
Status rows. Nothing else changes. When the script's configure line changes
(new formats), run the script again before rebuilding: the old libraries do
not gain decoders on their own, and a movie in a new format would answer e=3
or e=4 until they are rebuilt. The script is idempotent — same pinned tarball,
same sha256 check, fresh build folder each run.

The FFmpeg source is not vendored in this tree, and the prebuilt libraries are
build output, not source. The configure line lives in the script so the build
can be repeated and checked.

## Licence

This build is LGPL-2.1-or-later: no `--enable-gpl`, no `--enable-nonfree`.
The script copies `COPYING.LGPLv2.1` beside the libraries. Static linking and
giving the payload ELF away carries LGPL obligations (the licence text, and a
way to relink with a changed FFmpeg); keep that in mind before any public
release of a build that has FFmpeg in it. H.264/AAC patents are a separate
question no decoder choice settles.
