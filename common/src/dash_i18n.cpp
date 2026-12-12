#include "dash_i18n.h"

#include <cstdint>
#include <fmt/format.h>

namespace dash::xconfig {
uint32_t Language();  // kernel_xconfig.cpp
}

namespace dash::i18n {
namespace {

// Colonnes : anglais, français, allemand, espagnol, italien, portugais.
enum Col { kEn, kFr, kDe, kEs, kIt, kPt, kCols };

// XC_LANGUAGE (1 anglais, 2 japonais, 3 allemand, 4 français, 5 espagnol, 6 italien, 7 coréen, 8 chinois trad., 9 portugais,
// 10 chinois simpl., 11 polonais, 12 russe) -> colonne ; sans traduction : anglais.
Col Column() {
  switch (dash::xconfig::Language()) {
    case 3: return kDe;
    case 4: return kFr;
    case 5: return kEs;
    case 6: return kIt;
    case 9: return kPt;
    default: return kEn;
  }
}

constexpr const char* kText[static_cast<int>(Msg::kCount)][kCols] = {
    // kProgress
    {"Progress: {}", "Avancement : {}", "Fortschritt: {}", "Progreso: {}", "Avanzamento: {}", "Progresso: {}"},
    // kStep
    {"step {}/{}", "étape {}/{}", "Schritt {}/{}", "paso {}/{}", "fase {}/{}", "etapa {}/{}"},
    // kStartFirst
    {"First launch: the game is being recompiled for this system.",
     "Premier lancement : le jeu est recompilé pour ce système.",
     "Erster Start: Das Spiel wird für dieses System neu kompiliert.",
     "Primer inicio: el juego se está recompilando para este sistema.",
     "Primo avvio: il gioco viene ricompilato per questo sistema.",
     "Primeira execução: o jogo está sendo recompilado para este sistema."},
    // kStartEta
    {"Estimated time: about {} min.", "Durée estimée : environ {} min.", "Geschätzte Dauer: etwa {} Min.",
     "Tiempo estimado: unos {} min.", "Tempo stimato: circa {} min.", "Tempo estimado: cerca de {} min."},
    // kStartLong
    {"This can take a long time.", "Cela peut prendre longtemps.", "Das kann lange dauern.",
     "Puede tardar bastante.", "Può richiedere molto tempo.", "Isso pode demorar bastante."},
    // kStartAuto
    {"You will be notified when it is ready.", "Une notification vous préviendra quand il sera prêt.",
     "Du wirst benachrichtigt, sobald es bereit ist.", "Recibirás una notificación cuando esté listo.",
     "Riceverai una notifica quando sarà pronto.", "Você receberá uma notificação quando estiver pronto."},
    // kStartNotify
    {"A notification will appear at each step. To check the progress, select the game again.",
     "Une notification signalera chaque étape. Pour voir l'avancement, sélectionnez à nouveau le jeu.",
     "Jeder Schritt wird per Benachrichtigung gemeldet. Für den Fortschritt das Spiel erneut auswählen.",
     "Se mostrará una notificación en cada paso. Para ver el progreso, vuelve a seleccionar el juego.",
     "Una notifica segnalerà ogni fase. Per vedere l'avanzamento, seleziona di nuovo il gioco.",
     "Uma notificação indicará cada etapa. Para ver o progresso, selecione o jogo novamente."},
    // kStatusHead
    {"Recompilation in progress.", "Recompilation en cours.", "Neukompilierung läuft.", "Recompilación en curso.",
     "Ricompilazione in corso.", "Recompilação em andamento."},
    // kElapsed
    {"Elapsed: {} min", "Temps écoulé : {} min", "Vergangene Zeit: {} Min.", "Tiempo transcurrido: {} min",
     "Tempo trascorso: {} min", "Tempo decorrido: {} min"},
    // kLog
    {"Log: {}", "Journal : {}", "Protokoll: {}", "Registro: {}", "Registro: {}", "Registro: {}"},
    // kHide
    {"Hide", "Masquer", "Ausblenden", "Ocultar", "Nascondi", "Ocultar"},
    // kOk
    {"OK", "OK", "OK", "Aceptar", "OK", "OK"},
    // kFailHead
    {"The game can't be started.", "Le jeu ne peut pas être lancé.", "Das Spiel kann nicht gestartet werden.",
     "No se puede iniciar el juego.", "Impossibile avviare il gioco.", "Não é possível iniciar o jogo."},
    // kFailUnsupported
    {"This game is not supported yet.", "Ce jeu n'est pas encore pris en charge.",
     "Dieses Spiel wird noch nicht unterstützt.", "Este juego aún no es compatible.",
     "Questo gioco non è ancora supportato.", "Este jogo ainda não é compatível."},
    // kFailUnusable
    {"The game files can't be read.", "Les fichiers du jeu sont illisibles.", "Die Spieldateien sind nicht lesbar.",
     "No se pueden leer los archivos del juego.", "I file del gioco non sono leggibili.",
     "Os arquivos do jogo não podem ser lidos."},
    // kFailToolchain
    {"Build tools missing on this system: {}.", "Outils de compilation absents de ce système : {}.",
     "Auf diesem System fehlen Build-Werkzeuge: {}.", "Faltan herramientas de compilación en este sistema: {}.",
     "Strumenti di compilazione mancanti su questo sistema: {}.",
     "Faltam ferramentas de compilação neste sistema: {}."},
    // kFailTimeout
    {"The recompilation took too long and was stopped.", "La recompilation a pris trop de temps et a été arrêtée.",
     "Die Neukompilierung hat zu lange gedauert und wurde abgebrochen.",
     "La recompilación tardó demasiado y se detuvo.", "La ricompilazione ha richiesto troppo tempo ed è stata interrotta.",
     "A recompilação demorou demais e foi interrompida."},
    // kFailBuild
    {"The recompilation failed.", "La recompilation a échoué.", "Die Neukompilierung ist fehlgeschlagen.",
     "La recompilación falló.", "La ricompilazione non è riuscita.", "A recompilação falhou."},
    // kFailDetails
    {"Details are in the log.", "Le détail est dans le journal.", "Details stehen im Protokoll.",
     "Los detalles están en el registro.", "I dettagli sono nel registro.", "Os detalhes estão no registro."},
    // kReady
    {"{} is ready. Select it to play.", "{} est prêt. Sélectionnez-le pour jouer.",
     "{} ist bereit. Zum Spielen auswählen.", "{} está listo. Selecciónalo para jugar.",
     "{} è pronto. Selezionalo per giocare.", "{} está pronto. Selecione-o para jogar."},
};

struct StageText {
  const char* key;
  const char* text[kCols];
};
constexpr StageText kStages[] = {
    {"identify", {"identifying", "identification", "Erkennung", "identificación", "identificazione", "identificação"}},
    {"prepare", {"checks", "contrôles", "Prüfungen", "comprobaciones", "controlli", "verificações"}},
    {"extract", {"game files", "fichiers du jeu", "Spieldateien", "archivos del juego", "file del gioco",
                 "arquivos do jogo"}},
    {"scaffold", {"analysis", "analyse", "Analyse", "análisis", "analisi", "análise"}},
    {"codegen", {"recompiling code", "recompilation du code", "Code-Neukompilierung", "recompilación del código",
                 "ricompilazione del codice", "recompilação do código"}},
    {"shaders", {"shaders", "shaders", "Shader", "shaders", "shader", "shaders"}},
    {"compile", {"native build", "compilation native", "native Kompilierung", "compilación nativa",
                 "compilazione nativa", "compilação nativa"}},
    {"bootstrap", {"test run", "essai de démarrage", "Teststart", "prueba de inicio", "avvio di prova",
                   "teste de inicialização"}},
};

}  // namespace

const char* Text(Msg m) { return kText[static_cast<int>(m)][Column()]; }

std::string Format(Msg m, std::string_view a, std::string_view b) {
  try {
    return fmt::format(fmt::runtime(Text(m)), a, b);
  } catch (const fmt::format_error&) {
    return Text(m);
  }
}

std::string StageName(std::string_view stage) {
  for (const StageText& s : kStages)
    if (stage == s.key) return s.text[Column()];
  return std::string(stage);
}

std::string FailReason(std::string_view kind, std::string_view detail) {
  if (kind == "unsupported") return Text(Msg::kFailUnsupported);
  if (kind == "unusable") return Text(Msg::kFailUnusable);
  if (kind == "toolchain") return Format(Msg::kFailToolchain, detail);
  if (kind == "timeout") return Text(Msg::kFailTimeout);
  return Text(Msg::kFailBuild);
}

}  // namespace dash::i18n
