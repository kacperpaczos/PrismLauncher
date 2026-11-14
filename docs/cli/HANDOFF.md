# Wznowienie prac nad Prism CLI

> Uzupełnienie po checkpointcie: [pełny zapis działań tej rozmowy](SESSION-LOG-2026-10-22.md).
> Przy kolejnym zleceniu dokumentacyjnym HEAD wynosił `61844dc24`, ale zmienione
> były `launcher/cli/TaskRunner.cpp` i `.h`. Nie należą do opisanej poniżej
> weryfikacji 37/37; pozostawiono je poza commitem dokumentacji.

Stan zapisywany 2026-10-22 na polecenie użytkownika: zachować pracę lokalnie,
udokumentować recenzje i zamknąć agentów projektu. To checkpoint, nie deklaracja
gotowości produkcyjnej. W tej sesji nie wykonano push ani publikacji upstream.

## Aktualizacja kontraktu unattended

Bieżące drzewo: `/home/user/orca/PrismLauncher-kacperpaczos`, gałąź
`spike/mod-cli-refresh`. Opis poniższego checkpointu pozostaje historyczny.
Aktualny kontrakt i ścieżki anulowania opisuje [UNATTENDED-TASKS.md](UNATTENDED-TASKS.md).
Najnowsza weryfikacja R3: lokalny kod `49d94fdd4`, wrapper build PASS,
38/38 testów PASS i pięć smoke PASS; statusy findingów podano niżej.
Timeout/lifetime (1) pozostaje częściowo otwarty: zakończone taski są zwalniane,
kompozyty czekają na dzieci, ale surowe wskaźniki modeli i zagnieżdżona pętla
zdarzeń nadal wymagają szerszego projektu. Retry per operacja (2) jest przeniesione
na flagę tasków we wszystkich ścieżkach CLI; usunięto globalny default, bracket
i fallback headless. Jawne preferencje i istniejące adoptowane joby respektują flagę.

## Wejście dla następnego agenta

1. Otwórz `/home/user/orca/PrismLauncher-kacperpaczos`, sprawdź `git status --short`,
   `git branch --show-current` i `git log -8 --oneline`. Oczekiwana gałąź:
   `spike/mod-cli-refresh`. Zachowaj ewentualne nowe zmiany użytkownika.
2. Przeczytaj ten plik, [recenzję Codexa](CODEX-REVIEW-2026-10-21.md),
   [rejestr rewizji](REVISION-LOG.md) oraz `CONTRIBUTING.md`.
3. Uzgodnij rolę z użytkownikiem przed uruchamianiem innych agentów. Użytkownik
   wskazał, że Claude miał być nadzorcą, a Codex wykonawcą/niezależnym recenzentem;
   doszło do pomylenia rozmów. Nie odtwarzaj automatycznie starej orkiestracji.
4. Buduj i testuj wyłącznie przez wrapper kontenerowy:
   `./containers/spike-build.sh build`, potem `./containers/spike-build.sh test`.
   Host nie ma wymaganego `javac`. Testy mod/pack/instance korzystające z API
   traktuj osobno od offline CTest; zapisuj dokładny SHA i polecenia weryfikacji.
5. Pracuj na konkretnym otwartym findingu. Dla każdej poprawki zapisz: reprodukcję,
   zmianę, test, SHA oraz wynik niezależnej recenzji, jeśli faktycznie się odbyła.
   Sam commit lub zielony test nie oznacza akceptacji niezależnego recenzenta.

## Projekt i baza

Fork `kacperpaczos/PrismLauncher`: C++/Qt6 launcher z komendami mod, resource,
shader, texture, instance, settings, version, world, server, log, screenshot,
notes i status. JSON, kody wyjścia, wykonanie headless i request/response IPC.
Główne pliki: `launcher/cli/`, `launcher/Application.cpp`,
`launcher/ApplicationMessage.*`, `launcher/InstanceTask.*`,
`launcher/minecraft/ServersDat.*`, `libraries/LocalPeer/` i `tests/`.

Spike oparto na niestabilnej gałęzi PR #6193 (`cli_rebirth`), historyczny pin
`059625c8b89509fe5180384fd9db8432512e93a7`. Ryex ostrzegł o wielokrotnych rebase'ach.
Nie aktualizuj bazy ani nie publikuj zmian w ramach samego wznowienia.

## Co rzeczywiście zrecenzowano

- [Pierwotna niezależna recenzja tej rozmowy](CODEX-INITIAL-REVIEW-2026-10-21.md):
  snapshot `e0e3d1839`;
  build i 33/33 CTest przeszły. Wykryto problemy semantyki mutacji, tasków,
  timeoutów, IPC, importu, ścieżek i obsługi błędów. Sieciowych smoke testów
  w tej pierwszej sesji nie uruchamiano.
- Po niej wykonano serię commitów naprawczych `809e805e3`..`3a31871eb`
  i dokumentację `9a84365d0`.
- Osobna sesja Codexa zrecenzowała **`9a84365d0`**. Wynik:
  **changes requested — 7 FIXED, 9 PARTIAL**, dodatkowo pięć nowych uwag.
  Recenzent raportował build, **35/35 CTest** oraz sieciowe smoke mod/pack PASS.
  Pełna końcowa odpowiedź została zachowana w
  [CODEX-REVIEW-2026-10-21.md](CODEX-REVIEW-2026-10-21.md).
  Źródło: lokalna sesja Codex `01a16072-05ba-7a80-8a84-0c3cca2f90dc`,
  końcowa odpowiedź z 2026-10-21 22:00:55 UTC.
- Późniejsze commity: `325556829` zachowuje URL-e przy rozwiązywaniu ścieżek;
  `95b7d2f98` poprawia wynik błędu metadanych i strukturalne błędy faz mod update.
  Nie ma tu zapisanej niezależnej akceptacji tych późniejszych rewizji.

## Praca zastana przy checkpointcie

HEAD przed zapisem: **`95b7d2f98`**. Niezacomitowane były:

- `launcher/cli/ModCommands.cpp` i `.h`: wydzielenie `restoreDisabledMods`,
  wykonanie przywracania `.disabled` również po nieudanym batchu oraz raportowanie
  błędów przywracania zamiast samego ostrzeżenia.
- `tests/CliModRestore_test.cpp`: cztery przypadki — przywrócenie pobranych plików,
  pominięcie brakującego downloadu, błędy operacji na plikach i pusta lista.
- `tests/CMakeLists.txt`: rejestracja `CliModRestore`.

Te zmiany są zachowywane jako zastana praca. Test helpera nie dowodzi sam w sobie
poprawności całego asynchronicznego update'u. Weryfikacja batcha powinna obejmować
sukces jednego downloadu przy awarii drugiego i timeout w trakcie downloadu.
Commit zachowujący ten kod i testy: **`4ea75a44d`**
(`fix(cli): restore disabled mods after partial update failure`).
Ręczny scenariusz poprzedniego agenta zachowano w
`docs/cli/repro/verify-disabled-restore.sh` (API Modrinth; nieuruchamiany tutaj).
Przerwany przy zamykaniu nadzorcy eksperymentalny build w `/tmp/br` nie jest
zaliczonym dowodem weryfikacji. Nie kontynuuj go zamiast wspieranego wrappera.

## Otwarte sprawy i stan po R3

Ostatni zatwierdzony przez niezależną recenzję i wypchnięty przez koordynatora
snapshot to `125b90e64` (approved with nits). Poniższe poprawki są lokalne i
wymagają kolejnej recenzji; zielone testy nie zastępują tej recenzji.

1. **Timeout/lifetime — częściowo otwarte.** Kompozyty czekają na aktywne dzieci,
   odmowa anulowania nie daje fałszywego Aborted (`4a2eef065`), a reaper zwalnia
   zakończone taski. Nadal nie trzyma instancji/modeli. UNATTENDED-TASKS wymienia
   konkretne taski i późne operacje na plikach/modelach. InstanceList ma ownership
   unique_ptr, więc prawdziwy hold wymaga szerszej zmiany ownership i koordynacji
   usuwania/mutacji albo izolowanego procesu. Zagnieżdżona pętla nadal istnieje.
2. **Retry per operacja — zamknięte w CLI.** Flagi obejmują istniejące i późne
   dzieci; brak globalnego defaultu/bracketu/headless fallbacku. Domyślny GUI
   caller może dołączyć do taska unattended bez próby zmiany polityki
   (`11c250183`). Rzeczywisty failing NetJob nie wywołuje promptu (`d9518384c`).
3. **Import — polityka zaimplementowana, część walidacji otwarta.** Optional są
   disabled, nazwy/saves pozostają; blocked i niezaładowany recommended loader
   zwracają unsupported_unattended. Decyzje i ostrzeżenia są w tablicy warnings
   również dla błędów i IPC (`3578d3310`). Flame nie kontynuuje po failed/aborted
   downloadzie (`7f6368ad0`). Pełny offline CLI fixture Flame blocked/optional
   wymaga seam dla odpowiedzi providera HTTPS; na razie testowana jest rzeczywista
   faza downloadu Flame oraz CLI Modrinth optional. Ukryte wait-y akcji linked
   components są odrzucane (`a79a90ad6`); wybór wersji może być już zapisany,
   więc błąd nie oznacza rollbacku. Smoke sprawdza tę politykę (`1046062ee`).
4. **Ścieżki IPC — zamknięte dla bieżących klientów.** Cwd jest częścią requestu
   i scope dispatchu; external paths są rozwiązywane względem klienta, URL-e
   pozostają niezmienione (`ea2cb3112`, 49d94fdd4). Dotyczy też legacy importów
   nowych klientów. Stare requesty bez cwd zachowują fallback kompatybilności.
   Domyślny log i logiczne selektory world/screenshot są instance-relative.
5. **ServersDat — zamknięte dla mutacji CLI.** Nieznane, zagnieżdżone pola wpisu
   przeżywają edycję/reordering (`3d9803a29`). Pending save modelu GUI blokuje zapis
   CLI z server_list_busy (`caf1842d2`); otwarty edytor może odmówić wcześniej.
   Nie wprowadzono transakcji wobec zewnętrznych procesów.
6. **Raw output — zamknięte.** `d5bdb8ba9` tnie UTF-8 na granicy pełnego znaku;
   test przechodzi przez wszystkie pozycje limitu wokół emoji.
7. **Logi — zamknięte.** Read/seek errors pliku zwykłego nie są pustym sukcesem
   (`ff6760966`, test /proc/self/mem dla head/tail/all). Upload również sprawdza
   read error. Gzip upload był już dekompresowany; ten sam commit dodaje dowód
   na produkcyjnym helperze przygotowania uploadu.
8. **Mod update — błędy batcha zweryfikowane, lifetime nadal jak w (1).**
   `13df3f0ed` testuje rzeczywisty composite: jeden sukces + jedna porażka/timeout,
   zachowanie disabled i pojedynczą kopertę; CLI fixture sprawdza brak metadanych
   jako check_failed/exit 7. Testy rename/remove I/O pozostały zielone.
   `156c1f84b` poprawia rzeczywisty partial na exit 1 + partial=true, całkowita
   porażka nadal daje exit 7. `132e28791` raportuje installed per dependency i
   dołącza dependencies również do błędu. Live mod smoke obejmuje rzeczywisty
   update disabled i instalację zależności. Nie ma gwarancji atomowości ani
   przywrócenia disabled dla niekooperatywnego downloadu kończącego się później.
9. **IPC ramki zamknięte; izolacja GUI częściowa.** Malformed typy są odrzucane
   (`51fed00f2`), truncated/oversized/empty ramki są zrzucane przed dispatch,
   limit 8 MiB i deadline są wymuszane (`f9d49a5cf`), reply ID musi pasować
   (`cb701f2c4`). Prawdziwe sockety/subprocesy mają regresje.
   `bcc6fbbdf` blokuje mutacje instancji running, z otwartym edytorem, podczas
   konstrukcji edytora/usuwania i z brakującym katalogiem; force nie omija
   ochrony. Okna GUI są czasowo disabled w dispatchu. Nie jest to lease dla
   inline edits, queued/programmatic callbacks, nowo tworzonych okien,
   zewnętrznych writerów ani GUI po Incomplete. Pełna koordynacja z (1) nadal
   wymaga osobnego projektu; nie deklarować wszystkich mutacji GUI jako zamkniętych.

Weryfikacja R3: wrapper build/test oraz pięć smoke (mod, pack, instance, domain,
IPC); **38/38 PASS**, `100% tests passed, 0 tests failed out of 38`, 28,13 s,
na stanie źródeł `49d94fdd4` plus niniejsze dokumenty; wszystkie pięć smoke PASS.
Pierwszy instance smoke zgłosił oczekiwane
unsupported_unattended przy change-mc; po jawnej aktualizacji asercji sprawdza
również zachowany wybór wersji. Szczegóły kontraktu: [UNATTENDED-TASKS.md](UNATTENDED-TASKS.md).

## Dokumentacja i upstream

`SPIKE-ROADMAP.md` jest historyczną kroniką. Poprzednie stwierdzenie „all fixed”
nie było wynikiem akceptującej recenzji; zastępuje je status opisany powyżej.
Opis partial failure musi odzwierciedlać exit 1 dla rzeczywistych częściowych
błędów. Nie zakładaj kompletności maszynowych kodów w każdym `failed` bez testu.

Wątki: PrismLauncher/PrismLauncher #103, #6313, #6315, #6316, PR #6314 i #6193.
Stan upstream może się zmienić; przed opisaniem aktualnych decyzji przeczytaj je
przez `gh`. Ryex wspiera dobre CLI, ale wymaga projektu unattended task execution
i error paths; obecne sync-over-async wrappery nie mają jego akceptacji.
`CONTRIBUTING.md` zawiera politykę upstream dotyczącą udziału AI. Zachowaj jawne
pochodzenie pracy i oddziel lokalny fork od decyzji o zgłoszeniach upstream.

## Zakończenie agentów

W checkpointcie zamknięto przez Orca sesje projektu: Claude settings,
Codex re-review, aktywnego nadzorcę OpenCode w powiązanym worktree `makara`
oraz osierocony terminal `spike-resources`. Historia recenzji i rewizji została
przeniesiona z lokalnych sesji/ignorowanego `.scratch/` do śledzonych plików.
Pozostałe projekty użytkownika nie należą do zakresu zamykania.

W chwili przygotowania commitów pozostawała wyłącznie sesja Codexa zapisująca
checkpoint. Zaplanowano jej zamknięcie po przekazaniu wyniku użytkownikowi;
wykonania tej zaplanowanej operacji później nie potwierdzono.

## Wynik weryfikacji checkpointu

Kod zapisany w **`4ea75a44d`** (sprawdzono identyczny stan źródeł przed commitem):

- `./containers/spike-build.sh build`: PASS. Ninja ostrzegł o odzyskiwaniu pliku
  logu (`premature end of file; recovering`); build zakończył się kodem 0.
- `./containers/spike-build.sh test`: **37/37 PASS**, 0 błędów, 13,73 s.
  Obejmuje `CliModRestore`, `CliDomainSmoke` i `CliIpcSmoke`.
- `git diff --check`: PASS; składnia zachowanego skryptu repro (`bash -n`): PASS.
- Sieciowych smoke testów ani zachowanego repro w tej sesji nie uruchamiano.
- `clang-format` nie jest dostępny na hoście; nie wykonano osobnego formatowania.
- Nie wykonano nowej niezależnej recenzji poprawki `4ea75a44d`.

Dokumentacja jest zapisana w kolejnym commicie po `4ea75a44d`; jego SHA można
odczytać przez `git log -2 --oneline`. Drzewo ma być czyste po checkpointcie.
Wynik testów jest punktem startowym do dalszej recenzji, nie jej zastępstwem.
