# Automatyczny zapis zdarzeń DPF

Normalny firmware odczytuje EGT3 11B2, sadzę 114F/114E oraz surowe kanały 115B, 12E7, 134F, 11C1. Dane są przekazywane do rejestratora tylko przy wybranym CJCD i zgodnym CALID. Nie jest potrzebne równoczesne OBDeleven. Statusów bitowych i czterobajtowego czasu nie interpretuje się bez dalszej weryfikacji.

## Alarm i zapis są osobnymi mechanizmami

- Szacowany alarm: EGT3 >=550 °C przez 30 sekund; wyłączenie poniżej 450 °C przez 60 sekund; utrata świeżości daje brak danych. To nie flaga ECU.
- Rejestrator rozpoczyna zdarzenie przy EGT3 >=450 °C przez 15 sekund, aby zachować rozgrzewanie i możliwe fałszywe alarmy. Przed zdarzeniem przechowuje do 3 minut próbek w RAM.
- Próbka co 5 sekund: EGT3, sadza obliczona i zmierzona, surowe cztery statusy oraz maska świeżości. Brak aktualnego kanału daje puste pole; nie jest zamieniany na zero.
- Zakończenie po temperaturze poniżej 450 °C przez 120 sekund, po utracie EGT3 lub po zapełnieniu 900 próbek. Limit wynosi około 75 minut łącznie z buforem poprzedzającym. Utrata odczytu i schłodzenie są różnymi powodami zakończenia; żaden nie potwierdza ukończenia regeneracji ECU.

## Pamięć po wyłączeniu zasilania

Przy rozpoczęciu, co 60 sekund oraz przy zatrzymaniu zdarzenie jest zapisywane jako blob NVS. Pięć slotów (`event0`–`event4`) przechowuje do pięciu ostatnich zdarzeń. Jeden event zachowuje numer i slot przez wszystkie checkpointy. Najpierw zajmowane są wolne sloty, dopiero po ich zapełnieniu nowe zdarzenie zastępuje najstarsze. Nie zmieniano tabeli partycji ani nie kasowano NVS. Nagłe odłączenie może utracić okres od ostatniego udanego checkpointu (nominalnie do 60 s). Jeśli zapis NVS zawiedzie, log zgłosi błąd i nowsze próbki pozostaną tylko w RAM. Restart podczas zdarzenia nie jest oznaczany jako jego poprawne zakończenie.

Nie zapisuje się stale na flash całego przejazdu. Próbki przed zdarzeniem, które nie wywołało zapisu, znikają po odłączeniu. Jazda bez przekroczenia progu może więc dać „brak zapisanego zdarzenia” — to oczekiwane działanie.

## Pobieranie

Karta HIST w trybie szacowanym odczytuje metadane utrwalonych event0–event4: liczbę zajętych slotów (0–5), czas najnowszego zapisu i jego powód zakończenia. Podpis „HISTORIA DPF — SZACOWANA” odróżnia je od cykli potwierdzonych ECU. Czas liczy się od pierwszej do ostatniej próbki i zawiera rozgrzewanie/schłodzenie; nie jest czasem pracy samego alarmu. Zapis przerwany nie jest oznaczany jako udana regeneracja. Metadane odtwarzają się przy starcie i aktualizują dopiero po udanym zapisie NVS. Oddzielny TEST nie wchodzi do tej historii. Format blobów oraz stare klucze `event0`/`event1` nie zmieniły się, a przy starcie nowe oprogramowanie odczytuje je bez przenoszenia lub kasowania.

W panelu WWW i AP: „Sprawdź zapisane zdarzenie”, „Pobierz ostatnie zdarzenie DPF CSV” oraz lista archiwum z przyciskiem „Pobierz wybrane CSV”. Endpointy GET `/dpf/event-status`, `/dpf/event.csv` (najnowszy), `/dpf/events.json` (lista metadanych malejąco według numeru) i `/dpf/events/<numer>.csv` (wybrany zapis z numerem w nazwie) używają tego samego uwierzytelnienia Digest co panel. Pobierany jest utrwalony checkpoint, także podczas zapisu; pobranie nie usuwa zdarzenia ani nie zatrzymuje rejestratora. Brak lub nadpisanie wybranego zdarzenia daje błąd; odśwież listę.

CSV zawiera czas od uruchomienia źródłowej sesji i numer bootu, nie czas kalendarzowy. Cztery statusy zachowano w hex; 12E7 ma osiem cyfr, bo dane mają cztery bajty. Rodzaj liczbowy i skala tego kanału pozostają nieznane. Etykiety pochodzą z przechwyceń OBDeleven, nie pełnego opisu ODX.

Po naturalnej regeneracji wystarczy później włączyć sieć, pobrać CSV i przesłać do analizy. Nie trzeba obsługiwać telefonu podczas jazdy ani wywoływać regeneracji serwisowej.

## Weryfikacja do wykonania

## Zwykły przejazd i osobny TEST pamięci

Przycisk „Pobierz przejazd — ostatnie 10 min” pobiera `/dpf/trip.csv`: ostatnie 120 próbek co 5 s, niezależnie od temperatury. Jest to bufor RAM, więc trzeba pobrać go przed RESET/odłączeniem zasilania. Zawiera `ecu_link_fresh` oraz maskę świeżości kanałów; brak danych to puste pole. Sam brak danych DID nie musi oznaczać uszkodzonej magistrali.

„Utwórz TEST pamięci” zleca zapis osobnego bloba `test_event` w NVS. „Pobierz TEST — dane sztuczne” pobiera `/dpf/event-test.csv`, którego nagłówek jednoznacznie opisuje dane syntetyczne, a reason wynosi 100. Test nie jest zdarzeniem ECU, nie zmienia alarmu, nie zastępuje `event0`–`event4` i nie wstrzykuje temperatur do pomiarów. Po restarcie można pobrać identyczny plik i porównać jego hash.

Endpointy POST `/dpf/event-test-create` i `/dpf/event-test-restart` mają to samo uwierzytelnienie Digest co panel. Drugi jest narzędziem diagnostycznym do sprawdzenia trwałości: wymaga istniejącego bloba TEST, zleca bezpieczny restart po odpowiedzi HTTP i kasuje bufor RAM przejazdu. Przed jego użyciem pobrać zwykły przejazd; nie restartować monitora w trakcie rejestracji rzeczywistego zdarzenia. Programowy restart nie zastępuje próby nagłego odłączenia zasilania.

Kompilacja nie potwierdza działania w aucie. Wymagane: odpowiedzi na nowe DID, świeżość EGT3, alarm i jego zanik, zapis naturalnego zdarzenia, poprawne pobranie CSV oraz odzyskanie checkpointu po wyłączeniu zasilania. Brak zdarzenia w aktualnych warunkach nie dowodzi poprawności tych funkcji.

## Rozszerzenie obserwacyjne — 28.10.2026

Nowe zdarzenia i przejazdy zawierają dystans 1156, trendy sadzy (g/min, ciągłe okno 2–3 min) i stan/czas/przyczynę przełączenia alarmu. Trend jest obserwacyjny, bez wpływu na NIE GAŚ. Dokładne przełączenia pętli 1 s są dodatkowo zapisane w komentarzach nowego CSV zdarzenia; wartości 5 s nie zastępują tych czasów. Schłodzenie wygasza alarm, utrata danych przerywa ocenę; żaden stan nie potwierdza skutecznego zakończenia regeneracji ECU. Nowy opis WWW/AP: „Ocena alarmu szacowanego”.

Starszy format Event pozostaje bez zmian; nowe dane mają osobny wersjonowany blob evidence0/evidence1, z kontrolą numeru zdarzenia, bootu i liczby próbek. Stare zdarzenia i TEST są eksportowane w dotychczasowej postaci. To zastępuje wcześniejszą informację o niezmienionym zestawie kluczy/CSV wyłącznie dla nowych rozszerzonych zapisów. Szczegóły kodów i ograniczeń: docs/REGEN_EVIDENCE_2026-10-28.md.

## Kolejny etap — kontekst i znaczniki obserwacyjne (31.12.2026)

Progi alarmu, progi/limity rejestratora, źródła ECU, DEMO i okres próbkowania pozostają bez zmian. Nie dodano poleceń CAN ani odpytywanych DID/PID.

* Istniejące odczyty różnicy ciśnień DID 14F5 (U16, hPa) i obrotów PID 01 0C (U16 / 4, rpm) są zapisywane z niezależną świeżością maks. 15 s, tylko dla dopasowanego profilu CJCD/CALID. Brak danych to puste pole, nie zero.
* W nowych CSV przejazdu oraz zdarzenia z pasującym dodatkiem `context_schema=1` po dotychczasowych kolumnach są `dpf_delta_pressure_hpa`, `engine_rpm`, `observed_phase`, `distance_reset_marker`, `soot_drop_marker`.
* Znacznik resetu: po zaobserwowaniu alarmu szacowanego świeży dystans maleje o co najmniej 1 km między sąsiednimi próbkami (maks. 10 s odstępu). Znacznik spadku sadzy: oba odczyty są co najmniej 2 g poniżej swoich obserwowanych maksimów w ciągłym fragmencie, przez dwie kolejne próbki po zaobserwowaniu alarmu. Nie jest to dowód spalonej masy ani zakończenia cyklu ECU. Luki w danych kasują oczekujące porównania, ale nie wcześniej zaobserwowany znacznik.
* Znaczniki mają wartość 1 przy pierwszej obserwacji w danym eksporcie, 0 w pozostałych wierszach (0 nie oznacza potwierdzonego braku zjawiska). Trip jest krótkim buforem RAM, nie pełną historią cykli. Faza: `unavailable`, `before_alarm`, `hot_alarm`, `after_reset_hot`, `cooling` (EGT3 <450°C po alarmie), `after_alarm`. Rejestrowana faza może się cofnąć podczas ponownego rozgrzania. Żadna nie steruje ostrzeżeniem.
* HIST podczas zapisu pokazuje ostatnią próbkowaną fazę; na dole wskazuje znaczniki z ostatniego utrwalonego zapisu. Status WWW pokazuje, czy zaobserwowano znaczniki, także dla zgodnych starszych zapisów v2.
* `context0/context1` mają osobny format, magic, numer zdarzenia, boot i liczbę próbek. Zapis po dotychczasowym checkpointcie; zapisujemy tylko zajęte wiersze (maks. ok. 5,4 kB na slot). Brak, błąd lub niezgodność dodatku nie unieważnia Event ani Evidence; eksport starego CSV/TEST bez dodatku nie zmienia formatu. Nie zmieniono struktury ani kluczy starych zapisów lub partycji NVS. Wymaga próby na urządzeniu, restartu i porównania starych zapisów przed/po.

## Archiwum pięciu zdarzeń — rozszerzenie rozwojowe

- Nowe oprogramowanie czyta fizyczne sloty 0–4; nie zakłada zgodności numeru zdarzenia z parzystością slotu. Dwa stare rekordy pozostają w fizycznych slotach 0 i 1. Nieznany/uszkodzony lub nieczytelny slot pozostaje nietknięty. Nowe zapisy wybierają wolny, a następnie najstarszy poprawny slot; nieudany checkpoint ponawia zapis do tego samego slotu, bez usuwania innych zdarzeń.
- Dodatki `evidence0`–`evidence4` i `context0`–`context4` mają ten sam fizyczny slot oraz zgodność numeru, bootu i liczby próbek. Najpierw utrwalamy podstawowy Event, później dodatki; brak zgodnego dodatku nie oznacza braku zdarzenia. W wyniku przerwy zasilania pomiędzy zapisami dostępny może być tylko podstawowy CSV.
- NVS pozostaje 0x70000 (448 KiB); maksymalnie ok. 285 kB danych pięciu pełnych zdarzeń przed narzutem NVS i pozostałymi preferencjami. Wymaga sprawdzenia zapełnienia i przepełnienia na urządzeniu. Nie zmieniano partycji, nie kasowano NVS. Gdy zabraknie miejsca, log informuje o błędzie; program nie usuwa dodatkowych zdarzeń, aby odzyskać miejsce.
- Przed OTA pobierz najnowszy zapis i kopie dostępnych danych. Przed ewentualnym powrotem do starszego oprogramowania wyeksportuj wszystkie 5 zdarzeń: poprzedni firmware obsługuje tylko dwa sloty i zapis z parzystością sekwencji, więc nie jest zgodny z rozszerzonym archiwum. Nie można odzyskać wcześniej nadpisanych zdarzeń.
- To archiwum zdarzeń termicznych, nie pięciu potwierdzonych regeneracji ECU. Dokładne progi alarmu i rejestracji pozostają bez zmian. Test sprzętowy obejmuje zachowanie dwóch starych zapisów, pobranie pięciu różnych CSV, restart i nadpisanie tylko najstarszego po szóstym zdarzeniu (w ramach normalnej eksploatacji, bez inicjowania regeneracji serwisowej).
