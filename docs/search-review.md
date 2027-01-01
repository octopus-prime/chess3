# Review der Suche

Stand: `main`, Commit `cdf92ef`. Grundlage sind der Code und die Logs unter `matches/`.
Am Code wurde nichts geändert. Die Einschätzungen zur Wirkung sind Erwartungen, keine Messungen.

## Kurzfassung

Die Suche ist solide aufgebaut (PVS, Aspiration, TT, NMP, RFP, LMR, LMP, Futility, SEE,
Continuation History). Das größte Potenzial sehe ich nicht in neuen Pruning-Tricks, sondern hier:

1. Zeitmanagement: Bei knapper Uhr wird gar nicht mehr gesucht.
2. Wiederholungen werden erst beim dritten Auftreten erkannt.
3. TT und History werden nach jedem Zug weggeworfen.
4. Die Messmethode ist zu grob, um kleine Gewinne zu erkennen.

## 1. Fehler und Auffälligkeiten

### 1.1 Züge ohne Suche bei knapper Uhr (kritisch, inzwischen behoben)

Die folgende Beschreibung gilt für den Stand vor dem Fix. Jetzt gibt es ein Mindestbudget
von 5 ms (höchstens die halbe Restzeit), und ein Inkrement senkt die Reserve (ab 20 ms
Inkrement 100 ms statt 500 ms). Ohne Inkrement bleibt die volle Reserve.

[`clock_budget`](../src/engine/uci.cppm) reserviert `Move Overhead` für jeden der angenommenen
25 Züge, mit den Defaults also 500 ms. Liegt die Restzeit darunter, ist das Budget 0, auch bei
großem Inkrement. Die Engine spielt dann den ersten Zug der Zugliste.

Nachgestellt:

```text
position startpos moves e2e4 e7e5
go wtime 500 btime 500 winc 2000 binc 2000
=> bestmove e1e2      (keine info-Zeile)
```

Die README beschreibt den Fallback, spielerisch ist er aber ein Totalausfall.

**Vorschlag:** Den Overhead nur für wenige Züge reservieren, das Inkrement auch bei knapper Uhr
nutzen und, solange überhaupt Restzeit da ist, mindestens Tiefe 1 bis 4 zu Ende rechnen.

### 1.2 Wiederholung erst beim dritten Mal Remis (hoch)

[`search`](../src/engine/engine.cpp) und `qsearch` prüfen nur `threefold_repetition()`.
Innerhalb des Suchbaums sollte schon die erste Wiederholung als Remis zählen. Sonst sieht die
Engine Dauerschach erst viele Halbzüge später, verschwendet Knoten in Zugschleifen und kann in
Gewinnstellungen ins Remis laufen.

**Vorschlag:** `repetition() >= 2` als Remis werten, wenn das frühere Auftreten unterhalb der
Wurzel liegt. Die einfache Variante ist `height > 0`. An der Wurzel bleibt die Dreifachregel.

### 1.3 Nach jeder Suche wird alles gelöscht (hoch)

[`uci.cpp`](../src/engine/uci.cpp) ruft nach jedem `go` `engine.clear()` auf. Damit gehen TT,
History und Continuation History verloren.

Du hast das schon getestet (`matches/persistent-history`): +2,8 ± 6,9 Elo, also nicht
entschieden. Ich vermute, dass der Test die Idee unter Wert verkauft hat:
[`transposition_t::put`](../src/engine/transposition.cpp) kennt kein Alter und ersetzt den
Eintrag mit der kleinsten Tiefe. Bleibt die TT erhalten, belegen alte tiefe Einträge die Buckets
dauerhaft.

**Vorschlag:** Persistenz zusammen mit einem Generationszähler testen (Ersetzung nach
`depth - 8 * alter`). `matches/tt-replacement` (-2,8 ± 8,9) hatte bewusst kein Alter und ist
deshalb kein Gegenbeweis. Killer pro Suche löschen.

### 1.4 TT-Cutoff auch in PV-Knoten (mittel)

`EXACT`-Treffer brechen auch in PV-Knoten und an der Wurzel ab. Das kürzt die PV und übergeht
Wiederholungen und die 50-Züge-Regel. Mit persistenter TT wird das wichtiger.

**Vorschlag:** Cutoffs nur bei `!PV`, den TT-Zug weiter zur Sortierung nutzen.

### 1.5 Keine Skalierung zur 50-Züge-Regel (mittel)

Die Bewertung bleibt bis Halbzug 99 gleich. Die Engine hat keinen Anreiz, rechtzeitig einen
Bauern zu ziehen oder zu tauschen.

**Vorschlag:** Nach dem Eval-Cache skalieren, etwa `eval * (200 - halfmove) / 200`. Danach, weil
der Hash den Zähler nicht enthält. Mattwerte ausnehmen.

### 1.6 Kleinigkeiten

- Fail-hard und fail-soft sind gemischt: `qsearch` gibt beim Stand-Pat `beta` zurück, bei
  Zug-Cutoffs `score`. Konsequentes fail-soft liefert bessere TT-Schranken (eigener Test).
- `height == MAX_PLY - 1` in `qsearch` bewertet auch Stellungen im Schach statisch.
- `seldepth` ist immer 0.
- Eine abgebrochene Iteration wird komplett verworfen, auch wenn an der Wurzel schon ein
  besserer Zug gefunden war.
- An der Wurzel liefert die Remisprüfung sofort `DRAW` ohne PV, gespielt wird dann der erste
  legale Zug. Praktisch meist folgenlos, bei `height == 0` trotzdem besser weitersuchen.
- LMR ruft pro Zug zweimal `std::log` auf. Eine Tabelle ist billiger (nur NPS).
- NMP und die Zugerzeugung: Der Null-Zug läuft erst nach `generate_all_moves`, nur wegen
  `moves.size() > 8`. Ohne die Bedingung spart man die Erzeugung bei jedem NMP-Cutoff.

## 2. Ideen für mehr Spielstärke

### 2.1 Noch nicht getestet (soweit in `matches/` erkennbar)

| Priorität | Idee | Kurz | Aufwand |
|---|---|---|---|
| A | TT in der Quiescence | Probe und Store mit Tiefe 0, TT-Zug zuerst. Nur ein Pilot vorhanden (+70 ± 59, 40 Partien), kein voller Lauf. | klein |
| A | Internal Iterative Reduction | Ohne TT-Zug ab `depth >= 4` um 1 reduzieren. | sehr klein |
| A | TT-Score als bessere Eval | Passt die Schranke, den TT-Score für RFP, NMP und Futility statt `static_eval` nehmen. | klein |
| B | LMR auch für schlechte Schlagzüge | Züge mit SEE < 0 reduzieren. | klein |
| B | LMR-Feintuning | Reduktion 0 zulassen, History-Teiler 8192 und Formel variieren, in Cut-Knoten stärker reduzieren. | klein |
| B | History Pruning | Späte ruhige Züge mit stark negativer History bei kleiner Tiefe auslassen. | klein |
| B | SEE-Pruning für ruhige Züge | Züge, die Material einstellen, bei kleiner Tiefe auslassen. | klein |
| B | MVV als Gleichstandsregel | Schlagzüge mit gleichem SEE (z. B. PxP und QxQ) nach Opferwert sortieren. | klein |
| C | Razoring | Bei sehr schlechter Eval und kleiner Tiefe direkt in `qsearch`. | klein |
| C | Zeit nach Stabilität | Soft-Limit kürzen, wenn der beste Zug stabil ist, verlängern bei Wechsel oder Scoreabfall. | mittel |
| C | UCI-Option `Hash` | Fest 16 MiB sind bei längeren Zeitkontrollen knapp. | klein |
| später | Lazy SMP | Größter Gewinn bei mehreren Kernen, aber ein größerer Umbau. | groß |

### 2.2 Schon getestet, aber nicht entschieden

Diese Läufe lagen im Rauschen. Sie sind nicht widerlegt:

| Experiment | Ergebnis (5+0.05) | Partien |
|---|---|---|
| Check Extension | +10,3 ± 10,8 (kurzer strikter Lauf: -29 ± 28) | 640 |
| Qsearch-Delta 100 statt 150 | +8,7 ± 8,8 | 1000 |
| SEE-Margin 75 statt 100 | +5,5 ± 9,6 | 826 |
| Improving-LMR | +5,3 ± 9,3 | 718 |
| Pawn Correction (intra-search) | +3,5 ± 9,1 | 1000 |
| Persistente History/TT | +2,8 ± 6,9 | 1000 |
| Singular Extension | 0,0 ± 9,6 | 1000 |

Qsearch-Delta 100 und SEE 75 würde ich mit SPRT nachmessen, das kostet nur Rechenzeit.

### 2.3 Vorerst nicht weiterverfolgen

Static-Eval-Cache (-18,8), ProbCut (-10,1), Continuation-History-Varianten (-5,9 und -11,5),
RFP-Margin 60 (-8,7 und -8,3), Capture History (-5,2).

## 3. Messmethode

1000 Partien haben etwa ±9 Elo Fehler. Viele gute Änderungen bringen nur 3 bis 10 Elo und gehen
darin unter. Die Remisquote lag meist bei rund 80 %.

- [`scripts/match.py`](../scripts/match.py) kann schon `--sprt`. Nutzen und `--rounds` hoch genug
  setzen (mehrere tausend), damit der Test entscheiden kann.
- Ein unausgewogeneres Buch verwenden, z. B. `matches/books/avt_iccf_8m_more_unbalanced.pgn`.
- `--concurrency` auf die Zahl freier physischer Kerne setzen.
- Immer nur eine Änderung pro Test. Gewinne später zusätzlich bei längerer Zeit bestätigen,
  besonders bei Extensions und TT-Themen.

## 4. Empfohlene Reihenfolge

1. Zeitfehler beheben (1.1), mit Protokolltest, ohne SPRT-Zwang.
2. Wiederholung in der Suche (1.2).
3. TT in der Quiescence.
4. IIR, danach TT-Score als Eval.
5. TT-Alterung plus Persistenz (1.3 und 1.4 zusammen).
6. 50-Züge-Skalierung und die LMR- und Pruning-Ideen einzeln.
