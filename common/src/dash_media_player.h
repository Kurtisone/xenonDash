// Lecteur multimedia hote sous l'interface de lecture d'origine du Dashboard 13604.
// Voir docs/xam_services.md « Media ». Le decodage passe par Decoder (FFmpeg : media/xdmedia.h).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace dash::media {

// Host player in use: DASH_MEDIA_HOST is not 0 and libxdmedia.so is loaded. Otherwise the original player and its file list stay.
bool Enabled();

// `path` ends with the extension of a video container that only the host player reads (added to the media browser's list).
bool HostOnlyVideo(std::string_view path);

// One media file. Calls come from the playback thread only, except DurationMs/Width/Height/FrameRate (constant after open).
class Decoder {
 public:
  virtual ~Decoder() = default;
  virtual uint32_t DurationMs() const = 0;
  virtual uint32_t Width() const = 0;
  virtual uint32_t Height() const = 0;
  virtual double FrameRate() const = 0;
  // The picture shown at `ms`: Width() x Height() RGBA8 (R in the low byte). Times rise between two Seek() in forward play;
  // fast forward skips, rewind goes backwards. false: unchanged.
  virtual bool Frame(uint32_t ms, std::vector<uint32_t>& rgba) = 0;
  virtual bool VideoEnded() const = 0;
  virtual void Seek(uint32_t ms) = 0;
  // Stereo float PCM at 48 kHz; its own position: SeekAudio moves it alone. 0: ended.
  virtual bool HasAudio() const = 0;
  virtual void SeekAudio(uint32_t ms) = 0;
  virtual int Audio(float* stereo, int frames, uint32_t* end_ms) = 0;
};

// nullptr: the file is not readable.
std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& host_file);

}  // namespace dash::media
