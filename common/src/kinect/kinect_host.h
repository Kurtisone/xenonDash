// kinect - pilote hôte Linux du capteur Kinect Xbox 360 (modèle 1414), via libusb.
//
// Trois périphériques USB distincts :
//   045e:02ae  caméra (profondeur + couleur, points d'accès isochrones 0x82 / 0x81)
//   045e:02b0  moteur (inclinaison, LED, accéléromètre)
//   045e:02ad  audio (réseau de micros, demande un firmware : seulement détecté ici)
//
// Le protocole de la caméra est celui du PrimeSense PS1080 (commandes « GM » / « RB »
// par transferts de contrôle, registres, paquets isochrones à en-tête « RB »).
// L'API est thread-safe ; les callbacks sont appelés depuis le fil d'événements interne
// et doivent rester courts.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dash::kinect {

enum class Device { Camera, Motor, Audio };
enum class StreamKind { Depth, Color, Infrared };

// Résolution de profondeur. Le PS1080 de la Kinect 1414 n'annonce officiellement que le VGA ;
// le QVGA (registre de résolution = 0) est tenté mais non garanti (voir notes).
enum class DepthMode { Vga640x480, Qvga320x240 };

// Flux vidéo transporté par le point d'accès 0x81.
enum class VideoMode { BayerVga, InfraredVga };

struct DeviceInfo {
  bool present = false;      // vu sur le bus
  bool open = false;         // ouvert avec succès
  int bus = 0;
  int address = 0;
  uint16_t bcd_device = 0;   // version matérielle du descripteur (bcdDevice)
  std::string serial;        // iSerialNumber (peut être vide ou nul selon le périphérique)
  std::string product;
  std::string error;         // dernière erreur d'ouverture, y compris l'aide pour les droits
};

struct Frame {
  StreamKind kind = StreamKind::Depth;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t timestamp = 0;    // horodatage de l'en-tête de paquet (horloge du capteur)
  uint32_t index = 0;        // compteur d'images livrées pour ce flux
  uint32_t lost_packets = 0; // paquets manquants cumulés depuis le démarrage du flux
  std::vector<uint8_t> packed;   // image brute telle que reçue (profondeur 11 bits empaquetée, Bayer, IR)
  std::vector<uint16_t> depth;   // profondeur dépaquetée (0..2047, 2047 = invalide), seulement pour Depth
};
using FramePtr = std::shared_ptr<const Frame>;
using FrameCallback = std::function<void(const FramePtr&)>;
using HotplugCallback = std::function<void(Device, bool present)>;

struct MotorState {
  bool valid = false;
  int16_t accel_x = 0, accel_y = 0, accel_z = 0;  // brut, ~819 = 1 g
  double angle_deg = 0;      // angle courant (octet signé en demi-degrés ; 0x80 = inconnu → angle de l'accéléromètre)
  bool angle_known = true;   // false : le moteur a rendu 0x80 (en mouvement ou non calibré)
  uint8_t status = 0;        // 0 arrêté, 1 butée, 4 en mouvement (brut)
};

struct StreamStats {
  uint32_t frames = 0;
  uint32_t dropped = 0;         // images rejetées (paquets perdus ou taille inattendue)
  uint32_t lost_packets = 0;
  uint32_t last_bad_size = 0;   // taille de la dernière image rejetée pour taille inattendue
  // diagnostic bas niveau
  uint32_t iso_packets = 0;     // paquets isochrones reçus avec des données
  uint32_t iso_errors = 0;      // paquets isochrones en erreur
  uint32_t bad_magic = 0;       // paquets sans en-tête « RB »
  uint8_t last_header[12] = {}; // dernier en-tête de paquet vu
  int last_iso_status = 0;      // dernier statut d'un paquet isochrone en erreur (libusb)
};

class Host {
 public:
  Host();
  ~Host();
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  // Initialise libusb, énumère, ouvre ce qui est ouvrable, lance le fil d'événements.
  // Renvoie false si libusb est inutilisable. Un échec d'ouverture n'est pas fatal :
  // voir Info(...).error.
  bool Start();
  void Stop();   // arrête les flux, ferme tout, joint les fils

  // Re-énumère et retente les ouvertures échouées (appel synchrone).
  void Rescan();
  void SetHotplugCallback(HotplugCallback cb);
  bool HotplugNative() const;  // true : hotplug libusb ; false : sondage une fois par seconde

  DeviceInfo Info(Device d) const;
  bool IsOpen(Device d) const { return Info(d).open; }

  // ---- Caméra : passerelle brute PS1080 ----
  // Envoie une commande « GM » (opcode, charge utile in) et attend la réponse « RB ».
  // out/out_len : en entrée capacité, en sortie octets de charge utile reçus (hors en-tête 8 octets).
  bool Command(uint16_t opcode, const void* in, size_t in_len, void* out, size_t* out_len);
  bool ReadRegister(uint16_t reg, uint16_t* value);
  bool WriteRegister(uint16_t reg, uint16_t value);
  // Données de calibration, brutes, en lecture seule : registration (opcode 0x16, id 0x40 : 2 octets d'en-tête + 29 int32
  // LE) et paramètres fixes (opcode 0x04, plan zéro à +94). FetchAlgorithmParam : opcode 0x16 {id, 0, résolution, i/s, 0}.
  bool FetchRegInfoRaw(std::vector<uint8_t>* out);
  bool FetchAlgorithmParam(uint16_t id, uint16_t resolution, uint16_t fps, std::vector<uint8_t>* out);
  bool FetchZeroPlaneRaw(std::vector<uint8_t>* out);

  // ---- Flux ----
  bool StartDepth(DepthMode mode = DepthMode::Vga640x480);
  bool StartVideo(VideoMode mode = VideoMode::BayerVga);
  void StopDepth();
  void StopVideo();
  void StopStreams();
  bool DepthRunning() const;
  bool VideoRunning() const;
  void SetDepthCallback(FrameCallback cb);
  void SetVideoCallback(FrameCallback cb);  // couleur ou IR selon le mode
  FramePtr LastDepth() const;
  FramePtr LastVideo() const;
  StreamStats DepthStats() const;
  StreamStats VideoStats() const;
  // Attend une image plus récente que `after_index` (0 = n'importe laquelle) ; null au délai.
  FramePtr WaitDepth(uint32_t after_index, int timeout_ms);
  FramePtr WaitVideo(uint32_t after_index, int timeout_ms);

  // ---- Moteur ----
  bool SetTilt(int degrees);        // -31..31 (borné)
  bool StopMotor();                 // fige l'inclinaison courante
  bool GetMotorState(MotorState* s);
  bool SetLed(int mode);            // 0 éteint, 1 vert, 2 rouge, 3 jaune, 4 jaune clignotant, 5 vert clignotant, 6 rouge/jaune clignotant

  std::string LastError() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

// Dépaquetage 11 bits (flux de bits MSB d'abord, 8 pixels dans 11 octets).
void UnpackDepth11(const uint8_t* packed, size_t packed_len, uint16_t* out, size_t pixels);

}  // namespace dash::kinect
