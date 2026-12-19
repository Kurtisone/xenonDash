// Textes du mode de fenêtre dans la page « Reference Levels » du Dashboard (voir dash_flash_patch.h et kernel_xconfig.cpp).
//
// Mesure du 2026-12-19 (atime) : le Dashboard ne lit jamais flash/consoles.xzp ; ses ressources XUI sont les archives XUIZ intégrées à
// l'image de dash.xex (déjà en mémoire invitée, accessible en écriture, voir DashAppBase::OnPostSetup). Elles sont modifiées sur place
// (sur place : mêmes décalages). Archive XUIZ v3 : en-tête 22 octets {« XUIZ », version, taille totale, 0, taille de la table,
// nombre u16}, table {taille, décalage, longueur du nom, nom}, données contiguës) :
//  - dashSysCslSetOutputLevels.xur : texte anglais dans la table STRN (titre, description, liste « Standard\r\nIntermediate\r\nExpanded\r\n »
//    + 16 espaces) : remplacé à longueur égale (espaces), la table de sections du XUR reste valable ;
//  - <langue>\dashSysCslSetOutputLevels.xus (« XUIS » 02 01, taille u32 à 6, nombre u16 à 10, puis par chaîne : texte, 0, 4 octets) :
//    chaînes 0 = titre, 2 = description, 5 = liste (absente en zh-chs : le texte du XUR sert) ;
//  - [<langue>\]dashCSettingsStrings.xus (« XUIS » 02 02, taille u32 à 6, nombre u16 à 10, chaînes terminées par 0) : 477 « Expanded »,
//    479 « Intermediate », 480 « Standard » (valeur courante) et 481 « Reference Levels » (ligne de la page Display). Ces chaînes ne
//    servent qu'aux niveaux de référence tant que la prise AV est 4, 6 ou 8 (sub_92265508 : sinon niveau de noir, jamais ici).
#include "dash_flash_patch.h"

#include <algorithm>
#include <cstring>
#include <string>

#include <runtime/logging.h>
#include <runtime/rt_app.h>

#include <filesystem>
#include <fstream>

#include "dash_xam_runtime.h"


namespace dash::xamrt {
namespace {

struct Lang {
  const char* dir;  // préfixe de l'archive (« fr-fr\ »), vide = anglais
  const char *title, *desc, *windowed, *borderless, *fullscreen;
};

const Lang kLangs[] = {
    {"", "Window Mode",
     "Choose how the Dashboard is shown on your PC: in a window, in a borderless window the size of your desktop, or in exclusive "
     "full screen. The F11 key also switches between these modes.",
     "Windowed", "Borderless", "Fullscreen"},
    {"fr-fr\\", "Mode de fenêtre",
     "Choisissez comment le Dashboard s’affiche sur votre PC : dans une fenêtre, dans une fenêtre sans bordures de la taille du "
     "bureau, ou en plein écran exclusif. La touche F11 permet aussi de passer d’un mode à l’autre.",
     "Fenêtré", "Sans bordures", "Plein écran"},
    {"de-de\\", "Fenstermodus",
     "Legen Sie fest, wie das Dashboard auf Ihrem PC angezeigt wird: im Fenster, im randlosen Fenster in Desktopgröße oder im "
     "exklusiven Vollbildmodus. Mit der Taste F11 wechseln Sie ebenfalls zwischen den Modi.",
     "Fenster", "Randlos", "Vollbild"},
    {"es-es\\", "Modo de ventana",
     "Elige cómo se muestra el Dashboard en tu PC: en una ventana, en una ventana sin bordes del tamaño del escritorio o en pantalla "
     "completa exclusiva. La tecla F11 también cambia entre estos modos.",
     "Ventana", "Sin bordes", "Pantalla completa"},
    {"it-it\\", "Modalità finestra",
     "Scegli come viene mostrato il Dashboard sul PC: in una finestra, in una finestra senza bordi grande quanto il desktop o a "
     "schermo intero esclusivo. Anche il tasto F11 passa da una modalità all’altra.",
     "Finestra", "Senza bordi", "Schermo intero"},
    {"pt-br\\", "Modo de janela",
     "Escolha como o Dashboard é exibido no seu PC: em uma janela, em uma janela sem bordas do tamanho da área de trabalho ou em tela "
     "cheia exclusiva. A tecla F11 também alterna entre esses modos.",
     "Janela", "Sem bordas", "Tela cheia"},
    {"pl-pl\\", "Tryb okna",
     "Wybierz, jak Dashboard jest wyświetlany na komputerze: w oknie, w oknie bez ramki o rozmiarze pulpitu lub w wyłącznym trybie "
     "pełnoekranowym. Klawisz F11 również przełącza te tryby.",
     "Okno", "Bez ramki", "Pełny ekran"},
    {"ru-ru\\", "Режим окна",
     "Выберите, как Dashboard отображается на компьютере: в окне, в окне без рамки размером с рабочий стол или в эксклюзивном "
     "полноэкранном режиме. Клавиша F11 также переключает эти режимы.",
     "Окно", "Без рамки", "Полный экран"},
    {"ja-jp\\", "窓モード",  // formes courtes : la table de textes japonaise n'a que 33 octets pour ces 4 chaînes (sur place)
     "DashboardをPCでどのように表示するかを選びます。ウィンドウ、デスクトップと同じ大きさの枠なしウィンドウ、または排他的フルスクリーンから"
     "選べます。F11キーでも切り替えられます。",
     "窓", "枠なし", "全画面"},
    {"ko-kr\\", "창 모드",
     "PC에서 대시보드를 표시하는 방법을 선택합니다. 창, 테두리 없는 창, 전용 전체 화면 중에서 고를 수 있으며 F11 키로도 전환됩니다.",
     "창", "테두리 없음", "전체 화면"},
    {"zh-chs\\", "窗口模式",
     "选择 Dashboard 在电脑上的显示方式：窗口、与桌面大小相同的无边框窗口，或独占全屏。也可以按 F11 键切换。", "窗口", "无边框", "全屏"},
    {"zh-tw\\", "視窗模式",
     "選擇 Dashboard 在電腦上的顯示方式：視窗、與桌面同大小的無邊框視窗，或獨佔全螢幕。也可以按 F11 鍵切換。", "視窗", "無邊框", "全螢幕"},
};

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
void PutBe32(std::vector<uint8_t>& v, size_t o, uint32_t x) {
  for (int i = 0; i < 4; ++i) v[o + i] = uint8_t(x >> (24 - 8 * i));
}
void Append(std::vector<uint8_t>& v, const std::string& s) { v.insert(v.end(), s.begin(), s.end()); }

std::string Items(const Lang& l, const std::string& tail) {
  return std::string(l.windowed) + "\r\n" + l.borderless + "\r\n" + l.fullscreen + "\r\n" + tail;
}

// dashSysCslSetOutputLevels.xur : remplacement à longueur égale dans STRN (complété par des espaces).
bool PatchXur(std::vector<uint8_t>& x) {
  const Lang& en = kLangs[0];
  std::string s(x.begin(), x.end());
  auto same_len = [&](const std::string& from_prefix, const std::string& to, bool whole) {
    size_t i = s.find(from_prefix);
    if (i == std::string::npos) return false;
    size_t n = whole ? from_prefix.size() : s.find('\0', i) - i;
    if (to.size() > n) return false;
    s.replace(i, n, to + std::string(n - to.size(), ' '));
    return true;
  };
  const bool ok = same_len("Reference Levels", en.title, true) && same_len("Adjust the range of your console", en.desc, false) &&
                  same_len("Standard\r\nIntermediate\r\nExpanded\r\n", Items(en, ""), true);
  if (ok) x.assign(s.begin(), s.end());
  return ok;
}

// <langue>\dashSysCslSetOutputLevels.xus : chaînes 0 (titre), 2 (description), 5 (liste).
bool PatchOutputXus(std::vector<uint8_t>& x, const Lang& l) {
  if (x.size() < 12 || std::memcmp(x.data(), "XUIS", 4) != 0 || x[4] != 2 || x[5] != 1) return false;
  const uint32_t count = uint32_t(x[10]) << 8 | x[11];
  std::vector<uint8_t> out(x.begin(), x.begin() + 12);
  size_t p = 12;
  for (uint32_t i = 0; i < count; ++i) {
    const auto z = std::find(x.begin() + p, x.end(), uint8_t(0));
    if (z == x.end() || size_t(z - x.begin()) + 5 > x.size()) return false;
    std::string text(x.begin() + p, z);
    if (i == 0) text = l.title;
    else if (i == 2) text = l.desc;
    else if (i == 5) {
      const size_t sp = text.find_last_not_of(' ');
      text = Items(l, sp == std::string::npos ? "" : text.substr(sp + 1));  // même remplissage final (16 espaces)
    }
    Append(out, text);
    out.insert(out.end(), z, z + 5);  // zéro + 4 octets de liaison
    p = size_t(z - x.begin()) + 5;
  }
  if (p != x.size()) return false;
  PutBe32(out, 6, uint32_t(out.size()));
  x = std::move(out);
  return true;
}

// [<langue>\]dashCSettingsStrings.xus : chaînes 477, 479, 480, 481. Sur place : si la table dépasse sa taille d'origine, les textes du
// niveau de noir (483 description, 482 titre, 478 « Extended »), jamais affichés avec la prise 4/6/8, sont vidés jusqu'à ce qu'elle tienne.
bool PatchSettingsTable(std::vector<uint8_t>& x, const Lang& l) {
  if (x.size() < 12 || std::memcmp(x.data(), "XUIS", 4) != 0 || x[4] != 2 || x[5] != 2) return false;
  const uint32_t count = uint32_t(x[10]) << 8 | x[11];
  if (count < 484) return false;
  std::vector<std::string> strs;
  size_t p = 12;
  for (uint32_t i = 0; i < count; ++i) {
    const auto z = std::find(x.begin() + p, x.end(), uint8_t(0));
    if (z == x.end()) return false;
    strs.emplace_back(x.begin() + p, z);
    p = size_t(z - x.begin()) + 1;
  }
  strs[477] = l.fullscreen;
  strs[479] = l.borderless;
  strs[480] = l.windowed;
  strs[481] = l.title;
  auto total = [&] {
    size_t n = 12 + (x.size() - p);
    for (const auto& t : strs) n += t.size() + 1;
    return n;
  };
  for (uint32_t donor : {483u, 482u, 478u})
    if (total() > x.size()) strs[donor].clear();
  if (total() > x.size()) return false;
  std::vector<uint8_t> out(x.begin(), x.begin() + 12);
  for (const auto& t : strs) {
    Append(out, t);
    out.push_back(0);
  }
  out.insert(out.end(), x.begin() + p, x.end());  // queue éventuelle
  PutBe32(out, 6, uint32_t(out.size()));
  x = std::move(out);
  return true;
}

}  // namespace

std::vector<uint8_t> PatchConsolesXzp(const std::vector<uint8_t>& xzp) {
  if (xzp.size() < 22 || std::memcmp(xzp.data(), "XUIZ", 4) != 0 || Be32(&xzp[4]) < 3) return {};
  const uint32_t table_size = Be32(&xzp[16]);
  const uint32_t count = uint32_t(xzp[20]) << 8 | xzp[21];
  const size_t data_start = 22 + size_t(table_size);
  struct Entry {
    size_t table_pos;  // position de {taille, décalage} dans la table
    std::string name;
    uint32_t off;
    std::vector<uint8_t> data;
  };
  std::vector<Entry> entries;
  size_t p = 22;
  for (uint32_t i = 0; i < count; ++i) {
    if (p + 9 > xzp.size()) return {};
    Entry e;
    e.table_pos = p;
    const uint32_t size = Be32(&xzp[p]);
    e.off = Be32(&xzp[p + 4]);
    const size_t nlen = xzp[p + 8];
    if (p + 9 + nlen > xzp.size() || data_start + e.off + size > xzp.size()) return {};
    e.name.assign(reinterpret_cast<const char*>(&xzp[p + 9]), nlen);
    e.data.assign(xzp.begin() + data_start + e.off, xzp.begin() + data_start + e.off + size);
    p += 9 + nlen;
    entries.push_back(std::move(e));
  }
  int patched = 0;
  for (Entry& e : entries) {
    if (e.name == "dashSysCslSetOutputLevels.xur") {
      if (PatchXur(e.data)) ++patched;
      continue;
    }
    for (const Lang& l : kLangs) {
      const std::string dir = l.dir;
      if (!dir.empty() && e.name == dir + "dashSysCslSetOutputLevels.xus") {
        if (PatchOutputXus(e.data, l)) ++patched;
      } else if (e.name == dir + "dashCSettingsStrings.xus") {
        if (PatchSettingsTable(e.data, l)) ++patched;
      }
    }
  }
  if (patched < 2 + 2 * 11) return {};  // XUR + page (11 langues) + table (12 langues) : tout ou rien
  // Sur place : l'image du Dashboard désigne les entrées par leurs décalages (mesure du 2026-12-19 : une archive recompactée casse
  // System Settings). Table et décalages intacts ; les entrées modifiées sont plus courtes que l'original : leur en-tête XUIS dit la
  // vraie taille, la fin est remplie de zéros.
  std::vector<uint8_t> out = xzp;
  for (const Entry& e : entries) {
    const uint32_t size = Be32(&xzp[e.table_pos]);
    if (e.data.size() > size) {
      RTLOG_WARN("[flash] {} : version modifiée plus grande ({} > {} octets), ressources laissées telles quelles", e.name, e.data.size(), size);
      return {};
    }
    uint8_t* dst = out.data() + data_start + e.off;
    std::memcpy(dst, e.data.data(), e.data.size());
    std::memset(dst + e.data.size(), 0, size - e.data.size());
  }
  return out;
}

int PatchResidentArchives(uint8_t* membase, uint32_t base, uint32_t size) {
  uint8_t* image = membase + base;
  int patched = 0;
  static const uint8_t kMagic[8] = {'X', 'U', 'I', 'Z', 0, 0, 0, 3};
  for (uint64_t off = 0; off + 22 <= size; off += 0x80) {  // archives alignées sur 0x80 dans l'image (relevé 13604)
    if (std::memcmp(image + off, kMagic, 8) != 0) continue;
    const uint32_t total = Be32(image + off + 8);
    if (total < 22 || off + total > size) continue;
    const std::vector<uint8_t> orig(image + off, image + off + total);
    const auto out = PatchConsolesXzp(orig);
    if (out.empty()) continue;
    std::memcpy(image + off, out.data(), out.size());  // même taille : modifiée sur place
    RTLOG_INFO("[flash] ressources du Dashboard {:08X} : libellés du mode de fenêtre dans Reference Levels ({} octets, sur place)",
                base + uint32_t(off), orig.size());
    ++patched;
  }
  return patched;
}

}  // namespace dash::xamrt

namespace dash::xamrt {
namespace {
void SaveWindowMode(int mode) {
  std::error_code ec;
  const auto path = DataRoot() / "fenetre.txt";
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream f(path, std::ios::trunc);
  if (f) f << mode << "\n";
  RTLOG_INFO("[fenetre] mode {} rangé dans {} ({})", mode, path.string(), f ? "ok" : "échec");
}
}  // namespace

void InstallWindowModePersistence() {
  runtime::RuntimeApp::SetWindowModeSaver(&SaveWindowMode);
  std::ifstream f(DataRoot() / "fenetre.txt");
  int mode = -1;
  if (f >> mode && mode >= 0 && mode <= 2) {
    RTLOG_INFO("[fenetre] mode {} relu depuis {}", mode, (DataRoot() / "fenetre.txt").string());
    runtime::RuntimeApp::SetWindowMode(mode);
  }
}
}  // namespace dash::xamrt
