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
    // kUpdateTitle
    {"{}: rebuild recommended", "{} : recompilation recommandée", "{}: Neukompilierung empfohlen", "{}: se recomienda recompilar", "{}: ricompilazione consigliata", "{}: recompilação recomendada"},
    // kUpdateText
    {"Changes since this game was built:", "Changements depuis la construction de ce jeu :", "Änderungen seit dem Kompilieren dieses Spiels:", "Cambios desde que se compiló este juego:", "Modifiche da quando il gioco è stato compilato:", "Alterações desde que o jogo foi compilado:"},
    // kUpdateInternal
    {"Internal improvements.", "Améliorations internes.", "Interne Verbesserungen.", "Mejoras internas.", "Miglioramenti interni.", "Melhorias internas."},
    // kRebuild
    {"Rebuild now", "Recompiler maintenant", "Jetzt neu kompilieren", "Recompilar ahora", "Ricompila ora", "Recompilar agora"},
    // kPlayAsIs
    {"Play without rebuilding", "Jouer sans recompiler", "Ohne Neukompilierung spielen", "Jugar sin recompilar", "Gioca senza ricompilare", "Jogar sem recompilar"},
    // kOptionsHint
    {"Hold X while starting a game to open its options.", "Maintenez X en lançant un jeu pour ouvrir ses options.", "X beim Starten eines Spiels gedrückt halten, um seine Optionen zu öffnen.", "Mantén X al iniciar un juego para abrir sus opciones.", "Tieni premuto X all'avvio di un gioco per aprirne le opzioni.", "Segure X ao iniciar um jogo para abrir as opções dele."},
    // kOptionsTitle
    {"{}: options", "{} : options", "{}: Optionen", "{}: opciones", "{}: opzioni", "{}: opções"},
    // kOptionsText
    {"Frame limit for this game: {}\nFor all games: {}", "Limite d'images de ce jeu : {}\nPour tous les jeux : {}", "Bildratenlimit für dieses Spiel: {}\nFür alle Spiele: {}", "Límite de fotogramas de este juego: {}\nPara todos los juegos: {}", "Limite di fotogrammi di questo gioco: {}\nPer tutti i giochi: {}", "Limite de quadros deste jogo: {}\nPara todos os jogos: {}"},
    // kOptionsOld
    {"The limit applies once the game is rebuilt.", "La limite s'appliquera après recompilation du jeu.", "Das Limit gilt erst nach der Neukompilierung.", "El límite se aplicará tras recompilar el juego.", "Il limite varrà dopo la ricompilazione del gioco.", "O limite valerá após recompilar o jogo."},
    // kPlay
    {"Play", "Jouer", "Spielen", "Jugar", "Gioca", "Jogar"},
    // kThisGame
    {"This game: {}", "Ce jeu : {}", "Dieses Spiel: {}", "Este juego: {}", "Questo gioco: {}", "Este jogo: {}"},
    // kAllGames
    {"All games: {}", "Tous les jeux : {}", "Alle Spiele: {}", "Todos los juegos: {}", "Tutti i giochi: {}", "Todos os jogos: {}"},
    // kDefault
    {"default", "réglage général", "Standard", "general", "predefinito", "padrão"},
    // kAuto
    {"automatic", "automatique", "automatisch", "automático", "automatico", "automático"},
    // kNoLimit
    {"no limit", "sans limite", "ohne Limit", "sin límite", "senza limite", "sem limite"},
    // kFps
    {"{} fps", "{} images/s", "{} FPS", "{} fps", "{} fps", "{} fps"},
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
    // kUpdateTitle
    {"{}：再ビルドを推奨", "{}: 다시 빌드 권장", "{}：建議重新建置", "{}：建议重新构建", "{}: zalecana rekompilacja", "{}: рекомендуется пересборка"},
    // kUpdateText
    {"このゲームのビルド以降の変更点：", "이 게임을 빌드한 이후의 변경 사항:", "此遊戲建置後的變更：", "此游戏构建后的更改：", "Zmiany od czasu zbudowania gry:", "Изменения со времени сборки игры:"},
    // kUpdateInternal
    {"内部の改善。", "내부 개선.", "內部改進。", "内部改进。", "Usprawnienia wewnętrzne.", "Внутренние улучшения."},
    // kRebuild
    {"今すぐ再ビルド", "지금 다시 빌드", "立即重新建置", "立即重新构建", "Zrekompiluj teraz", "Пересобрать сейчас"},
    // kPlayAsIs
    {"再ビルドせずにプレイ", "다시 빌드하지 않고 플레이", "不重新建置直接遊玩", "不重新构建直接游玩", "Graj bez rekompilacji", "Играть без пересборки"},
    // kOptionsHint
    {"ゲーム開始時にXを押し続けるとオプションが開きます。", "게임을 시작할 때 X를 누르고 있으면 옵션이 열립니다.", "啟動遊戲時按住 X 可開啟選項。", "启动游戏时按住 X 可打开选项。", "Przytrzymaj X podczas uruchamiania gry, aby otworzyć jej opcje.", "Удерживайте X при запуске игры, чтобы открыть её параметры."},
    // kOptionsTitle
    {"{}：オプション", "{}: 옵션", "{}：選項", "{}：选项", "{}: opcje", "{}: параметры"},
    // kOptionsText
    {"このゲームのフレーム上限：{}\nすべてのゲーム：{}", "이 게임의 프레임 제한: {}\n모든 게임: {}", "此遊戲的影格上限：{}\n所有遊戲：{}", "此游戏的帧率上限：{}\n所有游戏：{}", "Limit klatek tej gry: {}\nWszystkie gry: {}", "Ограничение кадров этой игры: {}\nДля всех игр: {}"},
    // kOptionsOld
    {"上限は再ビルド後に適用されます。", "제한은 다시 빌드한 후 적용됩니다.", "上限在重新建置後生效。", "上限在重新构建后生效。", "Limit zadziała po rekompilacji gry.", "Ограничение начнёт действовать после пересборки."},
    // kPlay
    {"プレイ", "플레이", "開始遊戲", "开始游戏", "Graj", "Играть"},
    // kThisGame
    {"このゲーム：{}", "이 게임: {}", "此遊戲：{}", "此游戏：{}", "Ta gra: {}", "Эта игра: {}"},
    // kAllGames
    {"すべてのゲーム：{}", "모든 게임: {}", "所有遊戲：{}", "所有游戏：{}", "Wszystkie gry: {}", "Все игры: {}"},
    // kDefault
    {"共通設定", "기본값", "預設", "默认", "domyślnie", "общий"},
    // kAuto
    {"自動", "자동", "自動", "自动", "automatycznie", "авто"},
    // kNoLimit
    {"無制限", "제한 없음", "無上限", "无上限", "bez limitu", "без ограничения"},
    // kFps
    {"{} fps", "{} fps", "{} fps", "{} fps", "{} kl./s", "{} кадр/с"},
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

bool French() { return Column() == kFr; }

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
