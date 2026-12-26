# 0085 — Carry PCM across the port boundary in one layout, and skip a track the device cannot decode

- **Status:** Accepted on merge
- **Date:** 2026-12-25
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #2238

## Context

[#2238](https://github.com/LuisAhumadaMartens/Lux/issues/2238) reports that an MP4 or QuickTime file whose audio is
linear PCM or Apple Lossless (ALAC) plays its picture in silence, with no audio track and no message. Camera footage
commonly carries PCM. The MP4 demuxer treated every sample entry it did not know as a track to skip, and
`penumbra::CodecId` had no value for either codec, so playing them changes the port contract
([ADR-0016](0016-penumbra-port-contract.md)).

PCM is not one format. QuickTime and ISO files store it as 8, 16, 24 or 32-bit integers or 32 or 64-bit floats, in
either byte order, signed or unsigned, described by ten sample entries (`sowt`, `twos`, `raw `, `in24`, `in32`,
`fl32`, `fl64`, `lpcm`, `ipcm` and `fpcm`). A QuickTime sample table also counts one audio frame as one sample, so an
hour at 48 kHz is 172.8 million samples, far above the four million the demuxer indexes for one track.

A progressive file announces every track the demuxer can read, and the pipeline fails the whole load with
`LUX-4001` when the port refuses one of them. A new codec value would therefore turn a silent video into a failed
load on every port that does not decode it yet.

## Decision drivers

- A port adds PCM without writing byte-order or sample-width conversion, and no two ports can disagree about it.
- Umbra stays free of decoders: it may reorder bytes, but it does not decompress.
- A track that cannot be played is named in a warning, and the rest of the file still plays.
- No new dependency ([ADR-0014](0014-dependency-and-licensing-policy.md)).

## Considered options

1. **Describe the stored layout to the port** in a new structure, and let each port convert. Rejected: five ports
   would each carry the same conversion for every combination of width, byte order and signedness, and Android's
   `audio/raw` decoder and WebCodecs accept only some of them.
2. **Decode PCM and ALAC inside Umbra** and hand the port decoded buffers. Rejected: the contract has no decoded
   input, and an ALAC decoder in Umbra would be a second decoder path beside the port's.
3. **Umbra rewrites PCM into one layout; the port decodes ALAC.** Chosen.

## Decision

`penumbra::CodecId` gains `kPcm` and `kAlac`, and `penumbra::kApiVersion` becomes 41.

- **PCM is canonical at the boundary.** A `kPcm` sample holds whole frames of interleaved little-endian samples in
  the format named by `AudioInfo::sample_format`, which is `kU8`, `kS16`, `kS32` or `kF32` and nothing else.
  `codec_config` is empty, every sample is a key frame and the codec string is `pcm-u8`, `pcm-s16`, `pcm-s32` or
  `pcm-f32`, the names of the WebCodecs codec registry for the same layouts. Umbra converts on the way out of the
  demuxer: signed 8-bit moves to unsigned, 24-bit widens to 32 without losing a bit, 64-bit floats narrow to 32,
  and big-endian samples are swapped. A layout with no such form (unsigned samples wider than 8 bits, widths such
  as 12 or 20 bits, samples stored in containers wider than their width) is not played. A stored sample that ends
  inside a frame is cut to whole frames, and one shorter than a frame is left out.
- **The PCM layout is part of the decoder configuration.** For `kPcm` the sample format, sample rate and channel
  count in `AudioInfo` describe the encoded bytes, not only the decoded ones. A `config_change` may name another
  canonical layout, and a decoder that cannot follow it in place answers `kUnimplemented` from `WriteSamples` and
  is recreated, as for any configuration it cannot take in place.
- **ALAC is decoded by the port.** `codec_config` is the payload of the `alac` box as the demuxer found it: the
  four version and flag bytes and the 24-byte `ALACSpecificConfig`. The codec string is `alac`.
- **The MP4 demuxer groups PCM frames.** When the sample table stores one frame per sample, the demuxer indexes
  blocks of at most 1024 frames that never cross a chunk, so the per-track limit covers about a day of audio
  and a port receives samples of about 20 ms.
- **A track nothing can play is skipped with a warning.** The MP4 demuxer logs the track, its type and its
  four-character code when it skips an audio or video track. The progressive source asks the port's
  `CapabilityProvider::QueryDecoding` about each audio and video stream and leaves out a stream the port refuses,
  with a warning naming the codec, as long as another stream can be decoded. When the port can decode none of
  them, every stream is kept and the load fails with `LUX-4001` as before. The request is the one the player
  sends when it creates the track, a MIME type with the codec string in its `codecs` parameter included, so
  admission and initialisation cannot get different answers. The source decides once, when it opens: a later
  announcement of the same tracks neither revives a skipped track nor drops one that is playing, so the track
  lists an application saw stay true for the whole load.
- **The unit of admission is the sample description, not the track.** An MP4 or QuickTime track may list several
  sample descriptions with different codecs, and which of them the samples use is known only to the demuxer. The
  source therefore hands its question to the demuxer (`Demuxer::SetStreamAdmission`, set before the first byte),
  and the MP4 demuxer asks it once for every audio and video description. A description the port refuses is
  treated exactly as one the demuxer cannot read, which is what such a description was before this change: its
  samples are not delivered, the track is announced with a description that plays, and no `config_change` to the
  refused codec reaches the port. A track with PCM and AAC descriptions on a port without PCM plays its AAC,
  whichever comes first and whichever the fragments select. A track left with no description to play is skipped
  with the warning. Demuxers of containers with one codec per track keep the default, and the source filters
  their announcement as described above.
- **What is not played is not read.** A skipped track is never indexed and has no place in the read schedule or
  the seek map, and the samples of a description that is not played are passed over without fetching their bytes.
  A fault in data that is not played therefore cannot end the tracks that play. A track of a file without
  fragments whose samples all refer to descriptions that are not played is skipped too, so no track is announced
  that would never deliver a sample.
- **A lossless track never fails a file that opened before.** A PCM or ALAC track with an unreadable sample
  entry, a zero timescale or a sample table that cannot be indexed is skipped with the same warning, protected
  ALAC included. The same holds for a chunk that refers to a sample description the track does not have and for
  a sample above the size limit: the demuxer checks both when the file opens, so the track is refused before it
  is announced and not in the middle of playback.
- **The announcement describes the first sample.** A track with several sample descriptions is announced with
  the one its first played sample uses, not with the first in the list, so the layout a port is configured
  with is the layout of the bytes it receives. A fragmented track with no samples in `moov` is announced with
  the default description of its `trex` box when that one plays; a fragment whose `tfhd` selects another carries
  the `config_change`.
- **`canPlayType` answers for both.** `alac` and the four `pcm-` names are accepted in `video/mp4` and
  `audio/mp4` and passed to the port, with the named format in `AudioInfo::sample_format` for PCM, so the codec
  string a track reports gets the same answer the load would.

The desktop port decodes both with libavcodec: the `alac` decoder, and `pcm_u8`, `pcm_s16le`, `pcm_s32le` and
`pcm_f32le` for the four canonical layouts, added to the reviewed component list. Neither is patent-encumbered, so
the patent-free build keeps them.

## Consequences

- PCM and ALAC in MP4 and QuickTime files play on desktop. The web, Apple and Android ports report both as
  unsupported until they add them, so such a file plays there without that audio track and with a warning.
- A file with a supported picture and an audio codec the device lacks (AC-3 in a patent-free build, for example)
  now plays without sound, as browsers do, where it used to fail. The warning is the only signal: no event reaches
  the application yet.
- A track that changes to a sample description the device refuses used to hand the port a configuration it
  could not take. Those samples are now left out with a warning and the rest of the track plays. This holds for
  every codec, not only PCM and ALAC.
- A 64-bit float track loses precision below what a 32-bit float holds. Bit-exact output of such a track is not a
  goal of a player.
- Fragmented files keep their own sample boundaries: a fragment that stores one PCM frame per sample produces one
  small sample per frame.
- Matroska `A_PCM` and `A_ALAC` tracks and the files the FFmpeg fallback demuxer reads are unchanged and remain
  follow-up work.
