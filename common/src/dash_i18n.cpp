#include "dash_i18n.h"

#include <cstdint>
#include <fmt/format.h>

namespace dash::xconfig {
uint32_t Language();  // kernel_xconfig.cpp
}

namespace dash::i18n {
namespace {

// Colonnes : anglais, français, allemand, espagnol, italien, portugais (kText), puis japonais, coréen, chinois traditionnel,
// chinois simplifié, polonais, russe (kTextMore, mêmes lignes dans le même ordre).
enum Col { kEn, kFr, kDe, kEs, kIt, kPt, kJa, kKo, kZhT, kZhS, kPl, kRu, kCols };
constexpr int kBase = 6;

// XC_LANGUAGE (1 anglais, 2 japonais, 3 allemand, 4 français, 5 espagnol, 6 italien, 7 coréen, 8 chinois trad., 9 portugais,
// 10 chinois simpl., 11 polonais, 12 russe) -> colonne ; sans traduction : anglais.
Col Column() {
  switch (dash::xconfig::Language()) {
    case 3: return kDe;
    case 4: return kFr;
    case 5: return kEs;
    case 6: return kIt;
    case 9: return kPt;
    case 2: return kJa;
    case 7: return kKo;
    case 8: return kZhT;
    case 10: return kZhS;
    case 11: return kPl;
    case 12: return kRu;
    default: return kEn;
  }
}

constexpr const char* kText[static_cast<int>(Msg::kCount)][kBase] = {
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

constexpr const char* kTextMore[static_cast<int>(Msg::kCount)][kCols - kBase] = {
    // kProgress
    {"進行状況: {}", "진행률: {}", "進度：{}", "进度：{}", "Postęp: {}", "Прогресс: {}"},
    // kStep
    {"ステップ {}/{}", "단계 {}/{}", "步驟 {}/{}", "步骤 {}/{}", "krok {}/{}", "шаг {}/{}"},
    // kStartFirst
    {"初回起動: このシステム向けにゲームを再コンパイルしています。",
     "첫 실행: 이 시스템에 맞게 게임을 다시 컴파일하는 중입니다.",
     "首次啟動：正在為此系統重新編譯遊戲。",
     "首次启动：正在为此系统重新编译游戏。",
     "Pierwsze uruchomienie: gra jest rekompilowana dla tego systemu.",
     "Первый запуск: игра перекомпилируется для этой системы."},
    // kStartLong
    {"時間がかかる場合があります。", "시간이 오래 걸릴 수 있습니다.", "這可能需要一段時間。", "这可能需要一段时间。",
     "Może to potrwać długo.", "Это может занять много времени."},
    // kStartAuto
    {"準備ができたら通知されます。", "준비되면 알림이 표시됩니다.", "準備好後會通知您。", "准备好后会通知您。",
     "Otrzymasz powiadomienie, gdy będzie gotowe.", "Вы получите уведомление, когда всё будет готово."},
    // kStartNotify
    {"各ステップで通知が表示されます。進行状況を確認するには、もう一度ゲームを選択してください。",
     "각 단계마다 알림이 표시됩니다. 진행 상황을 보려면 게임을 다시 선택하세요.",
     "每個步驟都會顯示通知。若要查看進度，請再次選取遊戲。",
     "每个步骤都会显示通知。若要查看进度，请再次选择游戏。",
     "Każdy etap zostanie zasygnalizowany powiadomieniem. Aby zobaczyć postęp, wybierz grę ponownie.",
     "О каждом этапе будет показано уведомление. Чтобы узнать ход выполнения, выберите игру ещё раз."},
    // kStatusHead
    {"再コンパイル中です。", "다시 컴파일하는 중입니다.", "正在重新編譯。", "正在重新编译。", "Trwa rekompilacja.",
     "Идёт перекомпиляция."},
    // kElapsed
    {"経過時間: {} 分", "경과 시간: {}분", "已經過時間：{} 分鐘", "已用时间：{} 分钟", "Upłynęło: {} min", "Прошло: {} мин"},
    // kLog
    {"ログ: {}", "로그: {}", "記錄：{}", "日志：{}", "Dziennik: {}", "Журнал: {}"},
    // kHide
    {"非表示", "숨기기", "隱藏", "隐藏", "Ukryj", "Скрыть"},
    // kOk
    {"OK", "확인", "確定", "确定", "OK", "ОК"},
    // kFailHead
    {"ゲームを起動できません。", "게임을 시작할 수 없습니다.", "無法啟動遊戲。", "无法启动游戏。",
     "Nie można uruchomić gry.", "Не удалось запустить игру."},
    // kFailUnsupported
    {"このゲームはまだサポートされていません。", "이 게임은 아직 지원되지 않습니다.", "尚不支援此遊戲。",
     "尚不支持此游戏。", "Ta gra nie jest jeszcze obsługiwana.", "Эта игра пока не поддерживается."},
    // kFailUnusable
    {"ゲームのファイルを読み取れません。", "게임 파일을 읽을 수 없습니다.", "無法讀取遊戲檔案。", "无法读取游戏文件。",
     "Nie można odczytać plików gry.", "Не удаётся прочитать файлы игры."},
    // kFailToolchain
    {"このシステムにビルドツールがありません: {}。", "이 시스템에 빌드 도구가 없습니다: {}.",
     "此系統缺少建置工具：{}。", "此系统缺少构建工具：{}。", "Brak narzędzi kompilacji w tym systemie: {}.",
     "В этой системе отсутствуют средства сборки: {}."},
    // kFailTimeout
    {"再コンパイルに時間がかかりすぎたため中止されました。", "다시 컴파일하는 데 너무 오래 걸려 중단되었습니다.",
     "重新編譯耗時過長，已中止。", "重新编译耗时过长，已中止。", "Rekompilacja trwała zbyt długo i została przerwana.",
     "Перекомпиляция заняла слишком много времени и была остановлена."},
    // kFailBuild
    {"再コンパイルに失敗しました。", "다시 컴파일하지 못했습니다.", "重新編譯失敗。", "重新编译失败。",
     "Rekompilacja nie powiodła się.", "Не удалось выполнить перекомпиляцию."},
    // kFailDetails
    {"詳細はログをご覧ください。", "자세한 내용은 로그를 확인하세요.", "詳細資訊請見記錄。", "详细信息请见日志。",
     "Szczegóły są w dzienniku.", "Подробности в журнале."},
    // kReady
    {"{} の準備ができました。選択してプレイしてください。", "{} 게임이 준비되었습니다. 선택하여 플레이하세요.",
     "{} 已就緒。選取即可開始遊玩。", "{} 已就绪。选择即可开始游玩。", "Gra {} jest gotowa. Wybierz ją, aby zagrać.",
     "{} готова. Выберите её, чтобы играть."},
};

struct StageText {
  const char* key;
  const char* text[kCols];
};
constexpr StageText kStages[] = {
    {"identify", {"identifying", "identification", "Erkennung", "identificación", "identificazione", "identificação", "識別", "식별", "識別", "识别", "rozpoznawanie", "распознавание"}},
    {"prepare", {"checks", "contrôles", "Prüfungen", "comprobaciones", "controlli", "verificações", "チェック", "점검", "檢查", "检查", "kontrole", "проверки"}},
    {"extract", {"game files", "fichiers du jeu", "Spieldateien", "archivos del juego", "file del gioco",
                 "arquivos do jogo", "ゲームファイル", "게임 파일", "遊戲檔案", "游戏文件", "pliki gry", "файлы игры"}},
    {"scaffold", {"analysis", "analyse", "Analyse", "análisis", "analisi", "análise", "解析", "분석", "分析", "分析", "analiza", "анализ"}},
    {"codegen", {"recompiling code", "recompilation du code", "Code-Neukompilierung", "recompilación del código",
                 "ricompilazione del codice", "recompilação do código", "コードの再コンパイル", "코드 다시 컴파일", "重新編譯程式碼", "重新编译代码", "rekompilacja kodu", "перекомпиляция кода"}},
    {"shaders", {"shaders", "shaders", "Shader", "shaders", "shader", "shaders", "シェーダー", "셰이더", "著色器", "着色器", "shadery", "шейдеры"}},
    {"compile", {"native build", "compilation native", "native Kompilierung", "compilación nativa",
                 "compilazione nativa", "compilação nativa", "ネイティブビルド", "네이티브 빌드", "原生建置", "原生构建", "kompilacja natywna", "нативная сборка"}},
};

}  // namespace

const char* Text(Msg m) {
  const Col c = Column();
  return c < kBase ? kText[static_cast<int>(m)][c] : kTextMore[static_cast<int>(m)][c - kBase];
}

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
