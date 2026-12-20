/* PC port: the overlay's own texts in the game's language (smo_lang.h). The game's language is what nnmisc.c hands the
 * game (graphics.ini language, SMO_LANGUAGE); SMO_UI_LANG=en|de sets only the overlay's. German is there; every other
 * language keeps the English texts. A '*' in an entry stands for a changing part (a name, a number): the German side
 * has as many of them, in the same order. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "smo_lang.h"

const char *oe_language(void);                 /* nnmisc.c: "de", "en-US", ... */

static const char *const k_de[][2] = {
    /* the F1 menu */
    {"Debug menu", "Debug-Menü"}, {"Esc close", "Esc schließt"},
    {"Up/Down select   Left/Right change   Enter run", "Hoch/Runter wählen   Links/Rechts ändern   Enter ausführen"},
    {"PERFORMANCE", "LEISTUNG"}, {"GRAPHICS", "GRAFIK"}, {"AUDIO AND INPUT", "TON UND EINGABE"}, {"TOOLS", "WERKZEUGE"},
    {"Performance overlay", "Leistungsanzeige"}, {"Overlay position", "Position der Anzeige"}, {"Missing shader", "Fehlender Shader"},
    {"Anisotropic filtering", "Anisotrope Filterung"}, {"Resolution scale", "Auflösungsskalierung"}, {"Volume", "Lautstärke"},
    {"When in background", "Im Hintergrund"}, {"Mouse camera", "Mauskamera"}, {"Mouse sensitivity", "Mausempfindlichkeit"},
    {"Invert mouse Y", "Maus-Y umkehren"}, {"Controller (player 1)", "Controller (Spieler 1)"},
    {"Toggle fullscreen (F11)", "Vollbild an/aus (F11)"}, {"Screenshot (F12)", "Bildschirmfoto (F12)"},
    {"Save settings", "Einstellungen speichern"}, {"Close", "Schließen"},
    {"Off", "Aus"}, {"On", "An"}, {"Detailed", "Ausführlich"}, {"Top left", "Oben links"}, {"Top right", "Oben rechts"},
    {"Bottom left", "Unten links"}, {"Bottom right", "Unten rechts"}, {"Clock (lowest latency)", "Takt (geringste Latenz)"},
    {"Wait (correct picture)", "Warten (richtiges Bild)"}, {"Skip (no stutter)", "Überspringen (kein Ruckeln)"},
    {"Keep running", "Weiterlaufen"}, {"Pause game", "Spiel pausieren"}, {"Run muted", "Stumm weiterlaufen"},
    {"Game default", "Spielstandard"}, {"%d%%  (restart)", "%d%%  (Neustart)"},
    {"Automatic", "Automatisch"}, {"Automatic (none connected)", "Automatisch (keiner verbunden)"}, {"Not connected", "Nicht verbunden"},
    {"Player 1 uses this controller (saved)", "Spieler 1 nutzt diesen Controller (gespeichert)"},
    {"Player 1: the first controller that comes (saved)", "Spieler 1: der erste Controller, der kommt (gespeichert)"},
    {"Applies to textures loaded from now on", "Gilt für Texturen, die ab jetzt geladen werden"},
    {"Resolution scale: saved, applies after a restart", "Auflösungsskalierung: gespeichert, gilt nach einem Neustart"},
    {"Saved to config\\graphics.ini and controllers.ini", "Gespeichert in config\\graphics.ini und controllers.ini"},
    {"Screenshot saved to the album folder", "Bildschirmfoto im Album-Ordner gespeichert"},
    /* the numbers */
    {"game %.0f fps   %.2f ms   1%% low %.0f", "Spiel %.0f FPS   %.2f ms   1%% Tief %.0f"},
    {"%.2f ms   worst %.1f   1%% low %.0f", "%.2f ms   schlechteste %.1f   1%% Tief %.0f"},
    {"Draws %lld   Shader jobs %lld", "Zeichnungen %lld   Shader-Aufträge %lld"},
    {"Frame generation %s%s", "Bildgenerierung %s%s"}, {"display", "Bildschirm"},
    {"%dx%d   scale %d%%   vsync %s", "%dx%d   Skalierung %d%%   VSync %s"},
    {"on", "an"}, {"off", "aus"}, {"clock", "Takt"}, {"game %.0f", "Spiel %.0f"},
    /* the key overview */
    {"Keys", "Tasten"}, {"%s closes", "%s schließt"}, {"Shortcuts", "Kurzbefehle"}, {"amiibo menu", "amiibo-Menü"}, {"Prop hunt: object", "Prop Hunt: Objekt"},
    {"This overview", "Diese Übersicht"}, {"Console", "Konsole"},
    {"F11 fullscreen   F12 screenshot   Alt frees the mouse", "F11 Vollbild   F12 Bildschirmfoto   Alt gibt die Maus frei"},
    {"Mod buttons", "Mod-Tasten"}, {"keybinds.ini, launcher: Controls", "keybinds.ini, Launcher: Steuerung"},
    {"Jump / confirm", "Springen / bestätigen"}, {"Back", "Zurück"}, {"Cap", "Cappy"}, {"Cap throw", "Cappy-Wurf"},
    {"Left stick press", "Linken Stick drücken"}, {"Right stick press", "Rechten Stick drücken"},
    {"Camera behind", "Kamera nach hinten"}, {"Button R", "Taste R"}, {"Crouch / roll", "Ducken / rollen"}, {"Crouch", "Ducken"},
    {"Pause", "Pause"}, {"Map", "Karte"}, {"D-pad left", "Steuerkreuz links"}, {"D-pad up", "Steuerkreuz hoch"},
    {"D-pad right", "Steuerkreuz rechts"}, {"D-pad down", "Steuerkreuz runter"}, {"Move left", "Nach links laufen"},
    {"Move forward", "Nach vorn laufen"}, {"Move right", "Nach rechts laufen"}, {"Move back", "Nach hinten laufen"},
    {"Camera left", "Kamera links"}, {"Camera up", "Kamera hoch"}, {"Camera right", "Kamera rechts"}, {"Camera down", "Kamera runter"},
    {"Shake (motion)", "Schütteln (Bewegung)"}, {"Spin throw", "Drehwurf"},
    {"Left mouse", "Linke Maustaste"}, {"Right mouse", "Rechte Maustaste"}, {"Middle mouse", "Mittlere Maustaste"},
    {"Mouse 4", "Maus 4"}, {"Mouse 5", "Maus 5"}, {"Space", "Leertaste"}, {"Shift", "Umschalt"}, {"Left Shift", "Umschalt links"},
    {"Right Shift", "Umschalt rechts"}, {"Ctrl", "Strg"}, {"Left Ctrl", "Strg links"}, {"Right Ctrl", "Strg rechts"},
    {"Backspace", "Rücktaste"}, {"Left", "Links"}, {"Right", "Rechts"}, {"Up", "Hoch"}, {"Down", "Runter"}, {"Insert", "Einfg"},
    {"Delete", "Entf"}, {"Home", "Pos1"}, {"End", "Ende"}, {"Page Up", "Bild hoch"}, {"Page Down", "Bild runter"},
    {"Caps Lock", "Feststelltaste"},
    /* pop-ups and the title hint */
    {"ACHIEVEMENT UNLOCKED", "ERFOLG FREIGESCHALTET"}, {"No free player", "Kein Spieler frei"}, {"Player *", "Spieler *"},
    {"The host's save is slow to arrive", "Der Spielstand des Hosts kommt nur langsam an"},
    {"It is asked for again until it is here", "Er wird erneut angefragt, bis er da ist"},
    {"The host plays file *", "Der Host spielt Datei *"}, {"Load the same file to play together", "Lade dieselbe Datei, um zusammen zu spielen"},
    {"Your own save is back", "Dein eigener Spielstand ist zurück"}, {"The connection to the host ended", "Die Verbindung zum Host ist beendet"},
    {"Your own save is loaded in 3 s", "Dein eigener Spielstand wird in 3 s geladen"},
    {"The host's save could not be loaded", "Der Spielstand des Hosts konnte nicht geladen werden"},
    {"Leave and join again", "Verlasse das Spiel und tritt erneut bei"}, {"Your online game is open", "Dein Online-Spiel ist offen"},
    {"Now choose your save file in the title menu", "Wähle jetzt im Titelmenü deinen Spielstand"}, {"Saving ...", "Speichern ..."},
    {"The online menu opens once your game is saved", "Das Online-Menü öffnet sich, sobald dein Spiel gespeichert ist"},
    {"* joined your game", "* ist deinem Spiel beigetreten"}, {"* players are playing now", "* Spieler spielen jetzt"},
    {"ONLINE GAMES", "ONLINE-SPIELE"}, {"ONLINE GAME OPEN", "ONLINE-SPIEL OFFEN"},
    /* coop.c: what happens in the session */
    {"* connected (player * of *)", "* ist verbunden (Spieler * von *)"}, {"* disconnected", "* hat die Verbindung getrennt"},
    {"* lost the connection", "* hat die Verbindung verloren"}, {"They go on where they were when they join again", "Beim Wiederbeitritt geht es dort weiter, wo aufgehört wurde"},
    {"* is back", "* ist wieder da"}, {"They go on where they were", "Es geht dort weiter, wo aufgehört wurde"}, {"Welcome back", "Willkommen zurück"},
    {"You go on where you were", "Du machst dort weiter, wo du warst"}, {"You still hide", "Du versteckst dich weiter"}, {"You still seek", "Du suchst weiter"},
    {"You are still it", "Du bist immer noch dran"}, {"They count as found", "Gilt als gefunden"}, {"You count as found", "Du giltst als gefunden"},
    {"Players who are gone", "Fehlende Spieler"}, {"count as found", "gelten als gefunden"}, {"stay hidden", "bleiben versteckt"},
    {"A hider crashed or lost the", "Abgestürzt oder getrennt:"}, {"connection: still hidden, or", "weiter versteckt oder"}, {"found. They can come back", "gefunden. Rückkehr möglich"},
    {"session ended: *", "Sitzung beendet: *"}, {"session ended", "Sitzung beendet"},
    {"* refused: *", "* abgelehnt: *"}, {"joined *'s game as player *: *", "Dem Spiel von * als Spieler * beigetreten: *"},
    {"joining * ...", "Trete * bei ..."}, {"already in a session", "Bereits in einer Sitzung"}, {"* is not playable yet", "* ist noch nicht spielbar"},
    {"the game could not be opened", "Das Spiel konnte nicht geöffnet werden"}, {"no connection possible", "Keine Verbindung möglich"},
    {"could not join", "Beitreten fehlgeschlagen"},
    {"You cannot join: another version", "Beitritt nicht möglich: andere Version"}, {"You cannot join: other mods", "Beitritt nicht möglich: andere Mods"},
    {"You cannot join: another Atlas Recomp version", "Beitritt nicht möglich: andere Atlas-Recomp-Version"},
    {"* cannot join: another version", "* kann nicht beitreten: andere Version"}, {"* cannot join: other mods", "* kann nicht beitreten: andere Mods"},
    {"someone with another Atlas Recomp version could not join", "Jemand mit einer anderen Atlas-Recomp-Version konnte nicht beitreten"},
    {"the host has an older version", "Der Host hat eine ältere Version"}, {"the host has another version", "Der Host hat eine andere Version"},
    {"another Atlas Recomp version (the host has *)", "Andere Atlas-Recomp-Version (der Host hat *)"},
    {"This game is another version", "Dieses Spiel hat eine andere Version"},
    {"the host has * with Atlas Recomp *, you have * with Atlas Recomp *", "Der Host hat * mit Atlas Recomp *, du hast * mit Atlas Recomp *"},
    {"you have * with Atlas Recomp *, they have * with Atlas Recomp *", "Du hast * mit Atlas Recomp *, der andere hat * mit Atlas Recomp *"},
    {"both have the same version, but not the same build of it", "Beide haben dieselbe Version, aber nicht denselben Build davon"},
    {"The host has * with Atlas Recomp *, you have * with *", "Der Host hat * mit Atlas Recomp *, du hast * mit *"},
    /* the joining box (coop_save.c coop_join_screen) */
    {"JOINING", "BEITRITT"}, {"JOINING *", "BEITRITT: *"}, {"Joining *'s game", "Trete dem Spiel von * bei"},
    {"Connecting ...", "Verbinde ..."}, {"Connecting to the host ...", "Verbinde mit dem Host ..."},
    {"Steam or the network is asked to open the way", "Steam bzw. das Netzwerk baut die Verbindung auf"},
    {"Connected. Waiting for the host's save ...", "Verbunden. Warte auf den Spielstand des Hosts ..."},
    {"Your own save is backed up and comes back when you leave", "Dein eigener Spielstand wird gesichert und kommt zurück, wenn du gehst"},
    {"Receiving the host's save", "Empfange den Spielstand des Hosts"}, {"File *   * of * KB", "Datei *   * von * KB"}, {"* of * KB", "* von * KB"},
    {"Loading the host's save ...", "Lade den Spielstand des Hosts ..."}, {"The host's save is here", "Der Spielstand des Hosts ist da"},
    {"Go back to the title screen to load it", "Geh zurück zum Titelbildschirm, um ihn zu laden"},
    {"Waiting for the host to choose a file ...", "Warte, bis der Host eine Datei wählt ..."},
    {"Your game switches to the host's in * s - your own save is kept safe", "Dein Spiel wechselt in * s zu dem des Hosts - dein Spielstand bleibt sicher"},
    {"Switching to the host's game - your own save is kept safe", "Wechsle zum Spiel des Hosts - dein Spielstand bleibt sicher"},
    {"READY", "BEREIT"}, {"Loading the host's game (file *) ...", "Lade das Spiel des Hosts (Datei *) ..."},
    {"Choose file *, the host's", "Wähle Datei *, die des Hosts"}, {"Choose the file the host plays", "Wähle die Datei, die der Host spielt"},
    {"Everyone plays on the same save now", "Alle spielen jetzt auf demselben Spielstand"},
    /* the game modes (coop_mode.c) */
    {"HIDE AND SEEK", "VERSTECKEN"}, {"TAG", "FANGEN"}, {"You are it!", "Du bist dran!"}, {"* is it!", "* ist dran!"}, {"* is it now!", "* ist jetzt dran!"},
    {"Touch someone to pass it on", "Berühre jemanden, um es weiterzugeben"}, {"Do not let them touch you", "Lass dich nicht berühren"},
    {"You seek!", "Du suchst!"}, {"Wait in the Odyssey for * seconds", "Warte * Sekunden in der Odyssee"}, {"Hide!", "Versteck dich!"},
    {"You have * seconds. A captured enemy is a good disguise", "Du hast * Sekunden. Ein gekaperter Gegner ist eine gute Tarnung"},
    {"Go and find them!", "Such sie!"}, {"The seekers are on their way!", "Die Sucher sind unterwegs!"},
    {"Touch a hidden player to find them", "Berühre versteckte Spieler, um sie zu finden"}, {"Stay hidden until the time is up", "Bleib versteckt, bis die Zeit um ist"},
    {"* found you!", "* hat dich gefunden!"}, {"You found *!", "Du hast * gefunden!"}, {"* found *", "* hat * gefunden"},
    {"Now you seek too", "Jetzt suchst du mit"}, {"Nobody is hidden any more", "Niemand ist mehr versteckt"}, {"Still hidden: *", "Noch versteckt: *"},
    {"* touched you", "* hat dich berührt"}, {"Run!", "Lauf!"}, {"* passed it on", "* hat es weitergegeben"},
    {"The host ended the round", "Der Host hat die Runde beendet"}, {"The round is over", "Die Runde ist vorbei"}, {"Not enough players are left", "Es sind nicht mehr genug Spieler da"},
    {"Time is up!", "Die Zeit ist um!"}, {"You were it last: you lose", "Du warst zuletzt dran: verloren"}, {"* was it last and loses", "* war zuletzt dran und verliert"},
    {"The seekers win!", "Die Sucher gewinnen!"}, {"Everyone was found", "Alle wurden gefunden"}, {"The hiders win!", "Die Versteckten gewinnen!"},
    {"A round needs two players", "Eine Runde braucht zwei Spieler"}, {"Everyone must be in a kingdom", "Alle müssen in einem Land sein"},
    {"Ready to play", "Bereit zum Spielen"}, {"Start the round: pause menu, Online", "Runde starten: Pausemenü, Online"},
    {"Round over", "Runde vorbei"}, {"You seek in", "Du suchst in"}, {"It: *", "Dran: *"},
    {"Seeker   Hidden: *", "Sucher   Versteckt: *"}, {"Stay hidden   Hidden: *", "Bleib versteckt   Versteckt: *"}, {"Watching   Hidden: *", "Zuschauer   Versteckt: *"},
    /* prop hunt, the timer, watching, the kingdoms */
    {"PROP HUNT", "PROP HUNT"}, {"prop hunt", "Prop Hunt"}, {"Prop hunt", "Prop Hunt"}, {"Hide as an object of the", "Versteck dich als Objekt aus"}, {"kingdom. The seekers throw", "dem Land. Die Sucher werfen"}, {"Cappy to find you", "Cappy, um dich zu finden"},
    {"You have * seconds as an object", "Du hast * Sekunden und wirst ein Objekt"},
    {"*: another object   (* left)", "*: anderes Objekt   (noch *)"}, {"*: another object", "*: anderes Objekt"}, {"No other object in this round", "Kein Wechsel mehr in dieser Runde"},
    {"Your object is drawn in a moment", "Dein Objekt wird gleich ausgelost"}, {"Other objects", "Objektwechsel"}, {"How often a hider may change", "So oft darf man in einer Runde"},
    {"their object in a round, with", "sein Objekt wechseln, mit der"}, {"the button shown on screen", "Taste, die im Bild steht"}, {"Throw Cappy at suspicious objects", "Wirf Cappy auf verdächtige Objekte"},
    {"Stay hidden longer than the others", "Bleib länger versteckt als die anderen"}, {"Now you watch the others", "Jetzt schaust du den anderen zu"},
    {"Everyone gathers", "Alle kommen zusammen"}, {"The round begins once all are there", "Die Runde beginnt, sobald alle da sind"},
    {"Nothing to hide as here", "Hier gibt es keine Objekte zum Verwandeln"}, {"Choose another kingdom in the online menu", "Wähle im Online-Menü ein anderes Land"},
    {"Not everyone arrived", "Es sind nicht alle angekommen"}, {"Start the round again", "Starte die Runde noch einmal"},
    {"You win!", "Du gewinnst!"}, {"* wins!", "* gewinnt!"}, {"Hidden the longest: *", "Am längsten versteckt: *"}, {"Watching *   A: next", "Zuschauen: *   A: nächster"},
    {"Timer", "Timer"}, {"counts down", "runter"}, {"counts up", "hoch"}, {"Found players", "Gefundene"}, {"seek too", "suchen mit"}, {"watch", "schauen zu"},
    {"down: hidden until the end wins", "Runter: wer bis zum Ende"}, {"up: until all are found, who hid", "versteckt ist, gewinnt. Hoch: wer"}, {"the longest wins", "am längsten versteckt ist"},
    {"seek too: they join the seekers", "Suchen mit: sie helfen den"}, {"watch: they follow the ones", "Suchern. Schauen zu: sie sehen"}, {"still hidden", "den anderen Versteckten zu"},
    {"Drawn by lot, each player", "Werden verlost, jeder kommt"}, {"gets a turn", "einmal dran"}, {"Kingdoms", "Länder"}, {"here", "hier"},
    {"All players go there", "Alle Spieler reisen dorthin"}, {"Not reached in this save yet:", "Noch nicht freigespielt:"}, {"going there can mix up the story.", "kann die Story stören."},
    {"Press \1 twice to go", "Zum Reisen zweimal \1 drücken"}, {"Press \1 again to go", "Zum Reisen noch einmal \1"},
    {"Cap Kingdom", "Hutland"}, {"Cascade Kingdom", "Kaskadenland"}, {"Sand Kingdom", "Wüstenland"}, {"Lake Kingdom", "Seeland"}, {"Wooded Kingdom", "Forstland"}, {"Cloud Kingdom", "Wolkenland"},
    {"Lost Kingdom", "Verlorenes Land"}, {"Metro Kingdom", "Cityland"}, {"Snow Kingdom", "Polarland"}, {"Seaside Kingdom", "Küstenland"}, {"Luncheon Kingdom", "Schlemmerland"}, {"Ruined Kingdom", "Ruinenland"},
    {"Bowser's Kingdom", "Bowsers Land"}, {"Moon Kingdom", "Mondland"}, {"Mushroom Kingdom", "Pilz-Königreich"}, {"Dark Side", "Finstere Seite"}, {"Darker Side", "Stockfinstere Seite"},
    /* the online menu (smo_online.c) */
    {"Online games", "Online-Spiele"}, {"Online game", "Online-Spiel"}, {"Your online game", "Dein Online-Spiel"}, {"Host an online game", "Online-Spiel eröffnen"},
    {"Refresh the list", "Liste aktualisieren"}, {"Refresh", "Aktualisieren"}, {"No games found yet", "Noch keine Spiele gefunden"},
    {"Invitations", "Einladungen"}, {"Friends' games", "Spiele von Freunden"}, {"Public games", "Öffentliche Spiele"}, {"LAN games", "LAN-Spiele"},
    {"Lobby", "Lobby"}, {"Friends only", "Nur Freunde"}, {"Public", "Öffentlich"}, {"Private (invite only)", "Privat (nur Einladung)"}, {"LAN (no Steam)", "LAN (ohne Steam)"},
    {"Password", "Passwort"}, {"set", "gesetzt"}, {"none", "keins"}, {"Players", "Spieler"}, {"up to *", "bis zu *"}, {"Game mode", "Spielmodus"},
    {"co-op playthrough", "Koop"}, {"hide and seek", "Verstecken"}, {"tag", "Fangen"}, {"free roam", "Freies Spiel"},
    {"Follow the host", "Dem Host folgen"}, {"Time to hide", "Zeit zum Verstecken"}, {"Length of a round", "Rundenlänge"}, {"no limit", "ohne Ende"},
    {"Seekers at the start", "Sucher am Anfang"}, {"Open the game", "Spiel öffnen"}, {"Opening the game ...", "Öffne das Spiel ..."}, {"Joining ...", "Trete bei ..."},
    {"host", "Host"}, {"host, you", "Host, du"}, {"you", "du"}, {"hider", "versteckt"}, {"seeker", "Sucher"}, {"it", "dran"}, {"watching", "Zuschauer"},
    {"Invite friends (Steam)", "Freunde einladen (Steam)"}, {"Start a round", "Runde starten"}, {"End the round", "Runde beenden"},
    {"End the online game", "Online-Spiel beenden"}, {"Leave the online game", "Online-Spiel verlassen"},
    {", password", ", Passwort"}, {"invited you", "hat dich eingeladen"}, {"a friend's game", "Spiel eines Freundes"}, {"public", "öffentlich"},
    {"Other version: *", "Andere Version: *"}, {"No mods (you have mods)", "Keine Mods (du hast Mods)"}, {"No mods", "Keine Mods"}, {"Other mods: *", "Andere Mods: *"},
    {"Your own game", "Dein eigenes Spiel"}, {"Friends join you, and", "Freunde kommen zu dir, und"}, {"you choose the save file", "du wählst danach im"}, {"in the title menu after", "Titelmenü den Spielstand"},
    {"on: everyone travels with", "An: alle reisen mit dem"}, {"the host. off: moons are shared", "Host. Aus: Monde werden nur"}, {"only within a kingdom", "im selben Land geteilt"},
    {"Who can join", "Wer beitreten kann"}, {"Friends only: your Steam friends", "Nur Freunde: von Steam"}, {"Private: only who you invite", "Privat: nur wen du einlädst"}, {"LAN: this network, no Steam", "LAN: dein Netz, ohne Steam"},
    {"Co-op playthrough", "Koop"}, {"The story together on the", "Die Geschichte zusammen, auf"}, {"host's save: moons, coins", "dem Spielstand des Hosts:"}, {"and enemies are shared", "Monde und Münzen für alle"},
    {"Hide and seek", "Verstecken"}, {"Some seek, the others hide.", "Wer berührt wird, sucht mit."}, {"Whoever is touched seeks too.", "Gekaperte Gegner sind eine"}, {"Captured enemies are a disguise", "gute Tarnung"},
    {"Tag", "Fangen"}, {"One player is it. Whoever", "Einer ist dran. Wen er"}, {"they touch is it next. Who is", "berührt, ist als Nächster dran."}, {"it at the end loses", "Wer es am Ende ist, verliert"},
    {"Free roam", "Freies Spiel"}, {"Everyone on their own save,", "Jeder auf dem eigenen Stand,"}, {"in any kingdom. You see each", "in jedem Land. Ihr seht euch,"}, {"other, progress stays your own", "der Fortschritt bleibt deiner"},
    {"Roles are dealt out, the time", "Die Rollen werden verlost, die"}, {"runs at once. At least two", "Zeit läuft sofort. Mindestens"}, {"players must be in the game", "zwei müssen im Spiel sein"},
    {"Meanwhile the seekers wait", "Solange warten die Sucher in"}, {"in the Odyssey and cannot", "der Odyssee und können nicht"}, {"come out", "heraus"},
    {"Choosing roles", "Rollenauswahl"}, {"allowed", "erlaubt"}, {"allowed: everyone says in the", "Erlaubt: Jeder stellt im Menü"}, {"menu which role they want", "ein, welche Rolle er möchte"},
    {"My role", "Meine Rolle"}, {"any", "egal"}, {"seek", "suchen"}, {"hide", "verstecken"}, {"be it", "fangen"}, {"run", "weglaufen"},
    {"For the next rounds. If too", "Für die nächsten Runden."}, {"many want the same role, it", "Wollen zu viele dieselbe"}, {"is drawn by lot", "Rolle, entscheidet das Los"},
    {"The host lets you choose your role", "Du darfst deine Rolle wählen"}, {"Pause menu, Online", "Pausemenü, Online"},
    {"When the time is up, the round", "Ist die Zeit um, wird die"}, {"is decided", "Runde entschieden"},
};
#define N_DE ((int)(sizeof k_de / sizeof k_de[0]))

const char *fs_game_language(void);            /* nnfs.c: the LocalizedData folder the game reads ("EUde", "USen", ...; "" = none yet) */
static int is_de(const char *l) { return l && (l[0] == 'd' || l[0] == 'D') && (l[1] == 'e' || l[1] == 'E') && (!l[2] || l[2] == '-' || l[2] == '_'); }
int ui_german(void) {
    static int env = -1;
    if (env == -1) { const char *e = getenv("SMO_UI_LANG"); env = e && e[0] ? is_de(e) : -2; }
    if (env >= 0) return env;
    const char *g = fs_game_language();                /* what the game shows, once it has read a text */
    if (g && g[0]) return !_strnicmp(g + 2, "de", 2);
    return is_de(oe_language());                       /* before that: what it was asked for */
}
const char *ui_trf(const char *fmt) {
    if (!fmt || !ui_german()) return fmt;
    for (int i = 0; i < N_DE; i++) if (!strcmp(k_de[i][0], fmt)) return k_de[i][1];
    return fmt;
}
/* s against a pattern with '*': the parts that stood for them in cap[], as (start, length) */
static int match(const char *pat, const char *s, const char **cs, size_t *cl, int max) {
    int n = 0;
    const char *star = strchr(pat, '*');
    size_t pre = star ? (size_t)(star - pat) : strlen(pat);
    if (strncmp(pat, s, pre)) return -1;
    if (!star) return s[pre] ? -1 : 0;
    s += pre; pat = star + 1;
    for (;;) {
        const char *next = strchr(pat, '*');
        size_t seg = next ? (size_t)(next - pat) : strlen(pat);
        const char *at;
        if (!next) {                                         /* the last piece: at the end */
            size_t sl = strlen(s);
            if (sl < seg || strcmp(s + sl - seg, pat)) return -1;
            at = s + sl - seg;
        } else {
            char piece[128]; if (seg >= sizeof piece) return -1;
            memcpy(piece, pat, seg); piece[seg] = 0;
            at = strstr(s, piece);
            if (!at) return -1;
        }
        if (at == s || n >= max) return -1;                  /* a '*' stands for something */
        cs[n] = s; cl[n] = (size_t)(at - s); n++;
        if (!next) return n;
        s = at + seg; pat = next + 1;
    }
}
const char *ui_tr(const char *en, char *buf, size_t cap) {
    if (!en || !en[0] || !ui_german()) return en;
    int best = -1, bn = 0; size_t blit = 0; const char *bcs[4]; size_t bcl[4];
    for (int i = 0; i < N_DE; i++) {                        /* an exact entry, else the pattern with the most fixed letters */
        if (!strchr(k_de[i][0], '*')) { if (!strcmp(k_de[i][0], en)) return k_de[i][1]; continue; }
        const char *cs[4]; size_t cl[4];
        int n = match(k_de[i][0], en, cs, cl, 4);
        if (n <= 0) continue;
        size_t lit = strlen(k_de[i][0]) - (size_t)n;
        if (best < 0 || lit > blit) { best = i; bn = n; blit = lit; memcpy(bcs, cs, sizeof cs); memcpy(bcl, cl, sizeof cl); }
    }
    if (best < 0 || !buf || cap == 0) return en;
    size_t o = 0; int k = 0;
    for (const char *p = k_de[best][1]; *p && o + 1 < cap; p++) {
        if (*p == '*' && k < bn) { for (size_t j = 0; j < bcl[k] && o + 1 < cap; j++) buf[o++] = bcs[k][j]; k++; }
        else buf[o++] = *p;
    }
    buf[o] = 0;
    return buf;
}
