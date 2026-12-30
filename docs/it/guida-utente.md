# Guida utente

Scampi è un client desktop SSH e RDP. La GUI è `scampi`; la CLI complementare è
`scampi-cli`.

## Installazione e avvio

### Linux

Compila e installa in `/usr`:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j"$(nproc)"
sudo cmake --install build-release --prefix /usr
```

Dipendenze runtime: Qt 6 Widgets/Svg, D-Bus e glibc. Strumenti opzionali:

- `xfreerdp` per RDP
- `tmux` per sessioni terminale persistenti
- `bw` per Bitwarden
- `tailscale` per stato rete e controllo exit node

Il pacchetto Arch è in `packaging/arch`.

### Windows

Avvia `scampi-<versione>-windows-x64-setup.exe` per installare per l'utente
corrente (non servono diritti di amministratore), oppure estrai il pacchetto
portabile `scampi-windows-x64.zip`. La disinstallazione conserva connessioni e
impostazioni. Per creare entrambi i pacchetti segui
`packaging/windows/README.md`.

La GUI è `scampi.exe` e la CLI è `scampi-cli.exe`. `wfreerdp`/`mstsc`, `bw` e
`tailscale` vengono rilevati a runtime.

## Primo avvio e migrazione

Scampi usa directory dati e configurazione proprie (`scampi`, oppure `Scampi` su
Windows); le directory Linux `Scampi` esistenti vengono rinominate in `scampi`
automaticamente al primo avvio. Non modifica l'installazione Python Remmona.

Per importare database e impostazioni:

```bash
scampi-cli migrate
scampi-cli list
```

La migrazione conserva una copia del database legacy accanto al nuovo
`scampi.db`, importa in quest'ultimo e converte il QSettings INI in `config.toml`
quando presente. I dati Scampi esistenti vengono sostituiti, non duplicati, dopo
essere stati salvati come `scampi.db.bak-<timestamp>`. Dettagli, opzioni e
rollback sono in [Migrazione da Remmona](migrazione-remmona.md).

Senza migrazione l'app parte con database vuoto e impostazioni predefinite.

## Importazione da XPipe

**File → Importa da XPipe…** legge il vault di XPipe (default `~/.xpipe/storage`,
su Windows `%USERPROFILE%\.xpipe\storage`) senza modificarlo. Importa le
connessioni SSH, le connessioni RDP dirette (anche quelle create da XPipe a partire
da file `.rdp`) e RDP su SSH, con categoria (come gruppo), colore, pin, tag e note.
Password e passphrase salvate nel vault finiscono nel keyring di sistema. I
gateway SSH diventano jump host. Le connessioni già presenti (stesso nome, host,
porta e utente) vengono saltate: importare due volte non crea doppioni.

Il dialogo chiede anche quale client RDP usava XPipe. Viene letto dalle
preferenze di XPipe (`rdpClientType`); se mancano viene dedotto dal sistema
operativo (mstsc su Windows e macOS, Remmina su Linux). Correggilo se è sbagliato:

- **mstsc / client Microsoft**: le connessioni RDP vengono segnate da verificare.
  mstsc può aver salvato la password solo nelle credenziali di Windows, che non
  si possono esportare, e negoziava la sicurezza da solo (Scampi imposta Auto).
- **Remmina / FreeRDP**: Remmina usa FreeRDP come Scampi; vengono segnati solo i
  problemi indipendenti dal client.

I campi che Scampi non può riprodurre esattamente vengono segnati invece di essere
scartati: gateway RD e tunnel RDP (Scampi non tunnela RDP), opzioni `.rdp` senza
equivalente (copiate nella descrizione), credenziali da password manager o cifrate
per un altro utente del vault XPipe, file chiave mancanti e agenti SSH non
supportati. Le connessioni segnate mostrano ⚠ nella sidebar; il tooltip e il
dialogo di modifica elencano i motivi ed evidenziano i campi. Salvando la
connessione gli avvisi vengono rimossi.

Container Docker, script, shell, identità, VNC e gli altri tipi di voce XPipe non
vengono importati; il dialogo li elenca prima dell'importazione.

## Connessioni

La sidebar raggruppa le connessioni e mostra lo stato di raggiungibilità. Toolbar
e menu contestuale permettono creazione, modifica, duplicazione, pin, eliminazione,
Explorer, tunnel e connessione.

Badge di raggiungibilità:

- verde: raggiungibile e verificato. Per SSH l'host presenta la host key salvata
  per quella connessione; per RDP la porta risponde (RDP non ha una chiave da
  verificare).
- arancio: raggiungibile ma non verificato. L'host SSH risponde ma non c'è ancora
  una host key salvata. Alla prima connessione viene salvata la chiave verificata
  con `known_hosts` e il badge diventa verde.
- viola: la host key SSH è diversa da quella salvata (server reinstallato o
  possibile MITM). Scampi rifiuta la connessione; la card compare in
  "DA CONTROLLARE".
- rosso: non raggiungibile.
- nessun badge: non ancora controllato.

Verdi e arancio contano come online: compaiono sotto "RAGGIUNGIBILI" in dashboard
(con un pallino dello stesso colore), nel filtro Online e in "apri tutte le
raggiungibili".

Scorciatoie da tastiera:

| Scorciatoia | Azione |
|---|---|
| `Ctrl+Return` | Connetti la connessione selezionata |
| `Ctrl+D` | Disconnetti/chiudi la scheda corrente |
| `Ctrl+F` | Apri Explorer per la connessione selezionata |
| `Ctrl+B` | Mostra/nascondi barra laterale |
| `Ctrl+K` | Command palette |
| `Ctrl+T` | Gestione tunnel |
| `Ctrl+Shift+K` | Gestione chiavi SSH |
| `Ctrl+Shift+F` | Cerca nella sidebar |

### Connessione SSH

Campi richiesti:

- nome
- host e porta (default 22)
- username
- autenticazione: password, file chiave, SSH agent o keyboard-interactive
- passphrase chiave opzionale
- jump host opzionale
- gruppo, descrizione e colore opzionali

Le chiavi SSH possono essere scelte dal disco. Il key manager può generare,
importare, ispezionare, esportare la chiave pubblica ed eliminare chiavi gestite.
Password e passphrase sono nel keyring di sistema; se non disponibile, Scampi le
chiede solo per la sessione corrente.

La passphrase della chiave non viene chiesta all'apertura: Scampi la richiede
solo quando la chiave è cifrata e manca o non è valida. Nel campo «Passphrase»
dell'editor (autenticazione «Chiave SSH») la casella «Salva nel keyring»
controlla il salvataggio: una passphrase vuota salvata indica che la chiave non
è cifrata, mentre togliendo la spunta si elimina la voce salvata. Anche la
chiave di un jump host chiede la passphrase quando serve.

### Jump host

Un jump host è un'altra connessione SSH salvata. Scampi si connette al jump host,
apre un canale direct-tcpip e autentica il target attraverso quel canale. Target e
jump host possono avere utente, porta e metodo di autenticazione diversi.

### Host key

Alla prima connessione una host key sconosciuta resta in attesa. Verifica
l'impronta con il server prima di fidarti. Accettarla la aggiunge al
`known_hosts` di Scampi.

Una chiave cambiata per un host già noto viene rifiutata e non sostituita in
silenzio. Risolvi il cambio manualmente prima di riconnetterti.

## Terminale

Ogni connessione SSH apre una scheda terminale. Le schede mostrano stato e
statistiche della sessione. Chiudere una scheda terminale con la X nasconde solo
il terminale: finché una scheda Explorer usa la stessa sessione, questa resta attiva
e termina con l'ultima scheda Explorer. Ctrl+D ("Disconnetti") termina la sessione e
chiude le sue schede Explorer.

Comportamento supportato:

- output UTF-8 e layout di caratteri larghi/combinati
- propagazione del resize al PTY
- selezione e copia/incolla
- le sessioni tmux usano la modalità mouse di tmux: la rotella scorre in
  copy-mode, il trascinamento seleziona (scorrendo oltre i bordi) e copia negli
  appunti di sistema via OSC 52. In copy-mode i tasti vanno a tmux: premi
  `q`/Esc o torna in fondo con la rotella per scrivere di nuovo nella shell.
  Tieni premuto Shift per una selezione locale dello schermo visibile
- upload drag-and-drop nella directory remota corrente di Explorer, con limiti di dimensione
  e nome
- creazione e riconnessione a sessioni tmux, attive di default; si disattivano
  da Vista > «Usa tmux per le sessioni SSH». Il menu contestuale di una
  connessione SSH nella sidebar la apre nell'altro modo solo per quel terminale
  («Apri senza tmux» o «Apri con tmux»)
- colori ANSI della palette xterm standard, del tema attivo oppure di uno dei
  ~1000 schemi inclusi (Vista > Terminale > Colori > Schema colori…); i colori
  impostati dal remoto via OSC 4/10/11 hanno sempre la precedenza
- carattere del terminale scelto da Vista > Terminale > Carattere; le icone
  Nerd Font, i separatori Powerline e i glifi Material Design funzionano subito
  grazie al fallback JetBrainsMono Nerd Font Mono incluso nell'app (nessun font
  da installare)
- quando una connessione fallisce, l'errore mostra «Premi R per riprovare o Invio
  per chiudere»: R riprova, Invio chiude la scheda

Il motore terminale è nativo (`alacritty_terminal`), non un browser incorporato.

## Explorer

Apri Explorer dalla sidebar, dal menu Connessione o da una scheda SSH connessa. Se
la connessione non ha una sessione terminale, Scampi ne apre una in background
per Explorer e la chiude insieme all'ultima scheda Explorer di quella sessione.
Aprendo un terminale per la stessa connessione viene riusata quella sessione in
background — la shell esiste già — senza autenticarsi due volte. Explorer supporta:

- navigazione directory; accanto a ogni percorso: cartella superiore (↰),
  aggiorna (⟳), **+ Nuovo** (cartella, file vuoto o collegamento simbolico),
  ricerca (🔍) e apri nel terminale (>_). Il pannello remoto parte dalla home
  remota e mostra sempre percorsi assoluti
- il pannello con il focus è a piena opacità, l'altro è attenuato: le azioni da
  tastiera si applicano al pannello attivo
- tasti: Invio apre (una singola cartella viene aperta; i file selezionati si
  aprono con il programma predefinito, quelli remoti dopo il download in una
  cartella cache), F2 rinomina (un solo elemento), Canc elimina (remoto:
  definitivamente, dopo conferma; locale: nel cestino)
- menu contestuale (tasto destro) con tutte le operazioni: apri,
  carica/scarica, nuovo, rinomina, permessi, elimina, apri nel terminale,
  aggiorna. Il tasto destro seleziona l'elemento; «Nuovo» crea dentro la
  cartella cliccata, o accanto al file cliccato
- la ricerca filtra per nome la cartella corrente nel pannello in cui scrivi; dal
  menu del pulsante ricerca, «Ricerca speculare» applica lo stesso testo a
  entrambi i pannelli (la scelta viene salvata e vale per tutte le schede
  Explorer). Esc chiude la ricerca
- apri nel terminale: nel pannello remoto apre una nuova scheda terminale in
  quella cartella sulla stessa connessione SSH (senza nuovo login); nel pannello
  locale avvia `$TERMINAL` o il primo emulatore di terminale comune trovato
- upload e download, da pulsante, menu contestuale o trascinando tra i pannelli
- trascina dal file manager di sistema nel pannello remoto per caricare file e
  cartelle locali
- trascina dal pannello locale al file manager di sistema per copiare file
  locali; trascina dal pannello remoto per copiare file e cartelle remoti. I
  file remoti già in cache usano URL `file://` reali. Altrimenti Scampi offre la
  selezione come cartella WebDAV in sola lettura su `127.0.0.1`: il file manager
  la copia con il suo progresso mentre ogni file si scarica come riga
  «↓ File manager» nella coda trasferimenti. Annullare la copia nel file manager
  ferma il download; annullare una riga «↓ File manager» ferma l'intera copia
  nel file manager
- coda trasferimenti ridimensionabile con progresso, velocità, orari di
  inizio/fine, colonne ridimensionabili che riempiono sempre il pannello e
  annullamento
- selettore di protocollo nella toolbar: **SFTP** usa il bridge SFTP nativo
  (trasferimenti seriali o due paralleli); **rsync** esegue il comando `rsync`
  di sistema su `ssh` per upload e download, con sincronizzazione di intere
  cartelle in un colpo solo e opzioni archivio (`-a`), compressione (`-z`) ed
  eliminazione dei file extra durante la sincronizzazione delle cartelle
  (`--delete`). rsync usa le credenziali SSH della connessione e richiede
  `rsync` e `ssh` nel `PATH` locale. Navigazione remota, rinomina, elimina,
  permessi e creazione voci usano comunque SFTP. La policy sui symlink vale
  per entrambi i protocolli.
- upload da appunti
- validazione del nome prima della richiesta al server

I terminali aperti da Explorer condividono la connessione: chiudendo la
scheda terminale originale la connessione resta attiva in background finché
sono aperti; disconnettendola (Ctrl+D) terminano anche loro.

Navigazione e gestione file remote usano SFTP su un canale separato della
sessione SSH autenticata e non bloccano il terminale. I trasferimenti rsync
usano il client `ssh` di sistema e le credenziali salvate della connessione.

## Tunnel

La finestra tunnel crea port forwarding locale:

- porta locale, oppure `0` per una porta effimera
- host e porta remoti
- descrizione e target salvato opzionali

I tunnel mostrano contatori di byte live. Fermare un tunnel chiude listener e
relay attivi. I tunnel salvati sono preferenze, non processi persistenti: vanno
riavviati dopo il riavvio di Scampi.

## RDP

Crea una connessione di tipo RDP con host Windows, porta, username, dominio,
risoluzione, fullscreen, policy certificato, modalità rete e sicurezza.

Scampi avvia un backend RDP esterno:

- Linux: `xfreerdp`
- Windows: `wfreerdp` se installato, altrimenti `mstsc`

La scheda RDP mostra stato backend e coda del log. Backend mancante, errori
certificato e autenticazione fallita vengono classificati in messaggi leggibili.

## Bitwarden e Vaultwarden

Installa la CLI ufficiale `bw`. Nella finestra Bitwarden:

1. Scegli cloud o self-hosted.
2. Per self-hosted inserisci un URL `https://`.
3. Inserisci email e password.
4. Completa la verifica 2FA se richiesta.

Scampi salva solo la sessione CLI sbloccata nel keyring di sistema. Crea note
sicure `[Scampi]` per le connessioni e legge note legacy `[Remmona]`. La
sincronizzazione passa dalla CLI.

I campi importati vengono sanitizzati: caratteri di controllo, valori non stringa,
porte non valide e flag pin non validi vengono scartati. Errori e impronte host
locali non vengono caricati.

Se `bw` manca, il login mostra un messaggio di installazione; le connessioni
locali continuano a funzionare.

## Tailscale

Se `tailscale` è installato, dashboard e barra di stato mostrano stato backend e
indirizzo IPv4 Tailscale. La dashboard può richiedere `tailscale up` o
`tailscale down`.

Tailscale richiede normalmente che l'utente Scampi sia operator. Scampi non
esegue `sudo` o `pkexec`; gli errori di permesso includono il suggerimento
operator. Configura l'accesso operator con le istruzioni di Tailscale.

## Impostazioni, log e ripristino sessione

Le impostazioni sono TOML nel percorso config di Scampi:

```bash
scampi-cli settings
scampi-cli paths
```

Le impostazioni includono tema, sorgente e schema dei colori, famiglia e
dimensione del carattere del terminale, dimensione finestra, splitter, conferma
eliminazione, URL/email/SSL Bitwarden, keepalive, algoritmi SSH legacy e uso di
tmux, gruppi compressi, chiavi gestite e tunnel salvati.

I log sono nella directory dati Scampi. I segreti non vengono mai registrati.

### Report di crash

Se Scampi si blocca, una seconda istanza mostra una finestra con il report e i
pulsanti «Copia errore», «Riavvia Scampi» e «Apri cartella». I report restano in
`<dati>/scampi/crashes` (vengono conservati gli ultimi 20). Con un debugger
collegato la finestra non compare, ma il report viene scritto comunque.

All'avvio Scampi ripristina l'elenco delle sessioni SSH precedenti da
`last_session.json` dopo un breve ritardo. Credenziali mancanti generano una
richiesta. Il file di sessione legacy Remmona non viene importato.

## Risoluzione problemi

### Keyring non disponibile

Credenziali e sessione Bitwarden non possono essere salvate. Scampi continua a
funzionare e le chiede di nuovo quando servono. Verifica Secret
Service/libsecret su Linux.

### `bw` non trovato

Installa Bitwarden CLI e assicurati che `bw` sia nel `PATH` della sessione
desktop, non solo della shell interattiva.

### La finestra RDP non si apre

Verifica `xfreerdp` (Linux) o `wfreerdp`/`mstsc` (Windows) e la coda log della
scheda RDP. Su Wayland verifica che il compositor permetta la finestra esterna.

### Il toggle Tailscale viene rifiutato

Scampi non è operator o il backend non è attivo. Esegui `tailscale status` e
configura l'accesso operator. Scampi non eleva i privilegi.

### Una vecchia host key è cambiata

Non cancellare la voce `known_hosts` senza verificare. Controlla la nuova
impronta con l'amministratore del server. Scampi rifiuta le chiavi cambiate per
progettazione.

### La migrazione non ha importato le impostazioni

`scampi-cli migrate` legge `Remmona.conf`. Su Windows QSettings nativo può
risiedere nel registry invece che in un file INI; in quel caso reimposta le poche
preferenze in Scampi dopo aver migrato il database. Vedi la guida di migrazione.
