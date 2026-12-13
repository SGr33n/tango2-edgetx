# bw128x96 — adattamento dell'SD EdgeTX alla Tango 2 (128×96)

Il pacchetto ufficiale EdgeTX per questo tipo di schermo si chiama `bw128x64` (display 128×64). La Tango 2 ha un
display **128×96**: questo overlay sostituisce gli script Lua che hanno posizioni verticali fisse pensate per 64 righe.
Tutto il resto della SD (struttura, voci, altri script) è quello ufficiale. L'overlay contiene solo i file modificati.

## Cosa cambia
Negli script elencati sotto, ogni elemento del "corpo" (a partire da y = 30) è spostato in basso di
`OY = (LCD_H - 64) / 2` (16 px con 96 righe); la barra del titolo resta in alto. Con `LCD_H = 64` `OY` vale 0
e gli script si comportano come gli originali.

| File | Cosa |
|---|---|
| `SCRIPTS/WIZARD/wizard.lua` | scelta del tipo di modello (riquadri e testi) |
| `SCRIPTS/WIZARD/plane.lua`, `delta.lua`, `multi.lua` | pagine "Assign channel(s)" e simili |
| `SCRIPTS/TOOLS/ModelLocator.lua` | riga di avviso RSSI |
| `SCRIPTS/TELEMETRY/gplusl.lua` | schermata Google Plus Code |

## Aggiunto da noi
- `SCRIPTS/dinorun.lua`: gioco del dinosauro (nostro, non è nel pacchetto ufficiale), nella stessa cartella di `snake.lua`: si lancia dalla
  Gestione SD con "Execute", non compare nel menu Tools. Riscritto il 2026-11-01 come porting del gioco T-Rex di Chrome
  (`chromium/components/neterror/resources/dino_game`, file `trex.ts`, `obstacle.ts`, `horizon.ts`, `offline.ts`): stesse costanti, fisica del
  salto, ostacoli (gruppi di 1-3 cactus, pterodattili da velocità 8,5), distanze casuali, collisioni, punteggio. Il mondo di Chrome (600×150) è
  disegnato a metà scala; gli sprite vengono dallo sprite sheet 1x di Chrome, dimezzati e salvati come stringhe di byte. Non portati: modalità
  notte, animazione d'ingresso, record salvato fra le sessioni. Comandi: ENTER salta (rilascio anticipato = salto corto), rotella salta,
  PAGE o MENU tenuti = abbassarsi, EXIT esce. Provato in Lua 5.3 sul PC con `lcd` simulato e **sulla radio il 2026-11-03: funziona**.

## Non convertito
- `SCRIPTS/WIZARD/heli.lua`: usa tabelle di campi con le coordinate dentro, non basta spostare i disegni. Funziona come in 128×64
  (occupa la parte alta dello schermo).
- `snake.lua`: usa già `LCD_W` e `LCD_H`.
- Gli script `RGBLED` non disegnano nulla e TBS Agent Lite è di TBS.

## Stato
Modifiche fatte a mano su `edgetx-sdcard` (release `latest`, 2026-10-21) **senza un interprete Lua** per controllarle: sono solo
aggiunte `+OY` alle coordinate e una riga `local OY` in testa. Non provate sulla radio.

## Costruire la SD completa
```
tango2/tools/make-sdcard.sh <cartella-vuota> [--tag latest|v2.12.3] [--langs "en it"] [--agent <cartella con TBSAGENT e TBSAgent.lua>]
```
Scarica dalle release ufficiali (struttura e voci), applica questo overlay e controlla che ogni `.wav` sia PCM.
