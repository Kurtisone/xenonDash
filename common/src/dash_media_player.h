// Lecteur multimedia hote sous l'interface de lecture d'origine du Dashboard 13604 (DASH_MEDIA_HOST=1).
// Voir docs/xam_services.md « Media ». Le decodage passe par Decoder : un decodeur FFmpeg se branche dans OpenDecoder().
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace dash::media {

// One media file. Calls come from the playback thread only, except DurationMs/Width/Height/FrameRate (constant after open).
class Decoder {
 public:
  virtual ~Decoder() = default;
  virtual uint32_t DurationMs() const = 0;
  virtual uint32_t Width() const = 0;
  virtual uint32_t Height() const = 0;
  virtual double FrameRate() const = 0;
  // The picture shown at `ms`: Width() x Height() RGBA8 (R in the low byte). Times rise between two Seek() in forward play;
  // fast forward skips, rewind goes backwards. false: keep the previous picture.
  virtual bool Frame(uint32_t ms, std::vector<uint32_t>& rgba) = 0;
  virtual void Seek(uint32_t ms) = 0;
  // Audio (not wired yet): interleaved PCM pulled by the playback thread, its clock then drives the position.
};

// nullptr: the file is not readable.
std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& host_file);

}  // namespace dash::media
