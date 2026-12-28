# Architettura

Scampi mantiene la shell Qt Widgets di Remmona e sposta in Rust protocolli,
storage, credenziali e processi esterni. Il livello C++ gestisce presentazione e
orchestrazione; non implementa SSH, SFTP, SQLite, keyring, Bitwarden o
emulazione del terminale.

## Modello dei processi

```mermaid
flowchart LR
    UI["Shell Qt Widgets C++\napps/desktop"]
    ABI["ABI C\ncrates/scampi-bridge"]
    CORE["Crate Rust\nstorage, ssh, terminal, rdp,\nbitwarden, network, credentials"]
    DB[("scampi.db\nSQLite")]
    KEY[("Keyring di sistema")]
    EXT["Strumenti esterni\nbw, tailscale, xfreerdp,\nwfreerdp/mstsc, tmux"]

    UI -->|"stringhe JSON"| ABI
    ABI --> CORE
    CORE --> DB
    CORE --> KEY
    CORE --> EXT
```

`scampi-bridge` espone funzioni `extern "C"`. Le funzioni che restituiscono JSON
allocano una stringa liberata da C++ con `scampi_string_free`. Il lato Qt chiama
queste funzioni da `apps/desktop/rust_bridge.cpp` e conserva lo stato dei widget
in C++.

Il lavoro Rust di lunga durata non blocca il thread UI:

- ogni sessione SSH possiede un thread worker e un runtime tokio;
- SFTP usa un canale subsystem separato sulla stessa sessione autenticata;
- i frame del terminale vengono letti da un timer della UI;
- RDP, Tailscale e Bitwarden eseguono comandi esterni e riportano il risultato.

## Crate

| Crate | Responsabilità |
|---|---|
| `scampi-core` | percorsi XDG/`APPDATA`, permessi, impostazioni TOML, migrazione QSettings INI |
| `scampi-storage` | schema SQLite, CRUD, export/import, import del DB Remmona, avvisi di verifica |
| `scampi-xpipe` | import in sola lettura del vault XPipe: decifratura, mappatura SSH/RDP, rilevamento client RDP |
| `scampi-credentials` | astrazione keyring, servizio `scampi`, fallback `remmona` |
| `scampi-ssh` | login russh, host key, exec, SFTP, tunnel, chiavi |
| `scampi-terminal` | modello schermo `alacritty_terminal`, input PTY, copie OSC 52 e risposte alle interrogazioni |
| `scampi-rdp` | costruzione comandi FreeRDP/mstsc, validazione, classificazione log |
| `scampi-bitwarden` | login/sessione CLI `bw`, note sicure, sincronizzazione |
| `scampi-network` | netinfo LAN/VPN, parsing e comandi Tailscale |
| `scampi-reachability` | raggiungibilità TCP e confronto impronte host |
| `scampi-bridge` | ABI C stabile per l'app Qt |
| `scampi-cli` | comandi `migrate`, `list`, `settings`, `paths` |

## Percorsi dei dati

### Linux

| Scopo | Percorso |
|---|---|
| Database | `~/.local/share/scampi/scampi.db` |
| Impostazioni | `~/.config/scampi/config.toml` |
| Log | `~/.local/share/scampi/logs/` |
| Ultima sessione | `~/.config/scampi/last_session.json` |
| Cache di Explorer | `~/.cache/scampi/` |
| Database legacy | `~/.local/share/Remmona/remmona.db` |
| QSettings legacy | `~/.config/Remmona/Remmona.conf` |

`XDG_DATA_HOME` e `XDG_CONFIG_HOME` vengono usati se assoluti. Le directory
dati e config `Scampi` esistenti vengono rinominate in `scampi` minuscolo al
primo avvio.

### Windows

| Scopo | Percorso |
|---|---|
| Database, impostazioni, log | `%APPDATA%\Scampi\` |
| Database/impostazioni legacy | `%APPDATA%\Remmona\` |

`scampi-cli paths` stampa i percorsi risolti.

Le directory vengono create con permessi riservati all'utente dove supportato.
Su Unix anche database e impostazioni hanno permessi ristretti.

## Storage

SQLite è la fonte di verità per connessioni, gruppi, tag e collegamenti
connessione-tag. Lo schema viene creato al primo avvio e le colonne mancanti sono
aggiunte con `ALTER TABLE`, così i database Scampi più vecchi continuano a
funzionare.

Le connessioni SSH e RDP condividono la stessa tabella. `connection_type` vale
`ssh` o `rdp`; le colonne solo RDP sono null per SSH. Password e passphrase non
sono in SQLite: risiedono nel keyring di sistema, indicizzate per ID connessione
e percorso chiave.

`Storage::import_legacy` apre il database Python in sola lettura, ne scrive una
copia consistente accanto a `scampi.db`, salva un `scampi.db` non vuoto e
sostituisce le tabelle di destinazione in una transazione. Nelle directory legacy
non viene scritto nulla. `scampi.db` è un file separato.

## Credenziali

Il servizio keyring è `scampi`. Il credential store legge prima `scampi`, poi il
servizio Python `remmona`; un valore legacy viene copiato in avanti senza
cancellare la voce Python. I nomi account sono compatibili con Remmona:

- `conn_{connection_id}` per le password SSH
- `key_{key_path_con_slash_sostituiti}` per le passphrase delle chiavi
- `secret_sync_token` per il token Bitwarden
- `secret_bw_session` per la sessione CLI Bitwarden

Se il keyring non è disponibile, l'applicazione chiede le credenziali per la
sessione corrente invece di salvarle. I segreti non vengono mai scritti in TOML,
SQLite o nei log.

## SSH, SFTP e tunnel

`SshSession` possiede la connessione e un thread worker. La UI riceve i byte del
terminale e invia i tasti tramite il bridge. Exec e SFTP usano canali SSH separati
per non bloccare la lettura del terminale.

Politica host key:

- le chiavi sconosciute restano in attesa e non vengono fidate automaticamente;
- l'utente può fidarsi di una chiave sconosciuta; viene aggiunta a `known_hosts`;
- una chiave cambiata per un host noto non viene mai accettata o sovrascritta;
- le impronte sono locali per la UI di raggiungibilità e non vengono inviate a
  Bitwarden.

Le liste SFTP scartano `.`/`..`, nomi con separatori di percorso, percorsi
assoluti e nomi vuoti prima di raggiungere la UI.

Il drag and drop SFTP usa solo URL: nessun MIME binario privato raggiunge altre
applicazioni. I drop interni si riconoscono da `QDropEvent::source()` e dagli
elementi correnti del pannello sorgente. I trascinamenti locali e quelli remoti
già in cache portano URL `file://`. Un trascinamento remoto a freddo (file e
cartelle) registra un token monouso su `SftpDavServer`, un server WebDAV in sola
lettura su `127.0.0.1`, e porta URL `webdav://` (KIO) o `dav://` (GVfs) sotto
`/<token>/`. Il file manager elenca le cartelle con `PROPFIND` e ricrea l'albero
da sé; ogni `GET` avvia un trasferimento SFTP verso un file di staging privato e
la risposta trasmette quel file mentre cresce, con il `Content-Length` preso dal
trasferimento. Chiudere una risposta prima dell'ultimo byte annulla il suo
trasferimento; annullare una riga del trascinamento nella coda interrompe tutte
le risposte aperte di quel trascinamento e risponde `410 Gone` alle successive.
Un corpo incompleto termina sempre con una connessione interrotta, mai con una
chiusura pulita. I symlink seguiti si classificano provando a elencarli e i cicli
appaiono come cartelle vuote. Le altre piattaforme mantengono la promessa
URI-list. Qt Network è linkato solo per questo server.

I tunnel creano un listener locale e un canale direct-tcpip per ogni connessione
locale accettata. I contatori di byte sono aggiornati a ogni blocco. Fermare un
tunnel chiude listener e relay e rimuove le statistiche.

## Terminale

`scampi-terminal` usa `alacritty_terminal` come modello schermo. Il widget Qt
legge i frame, disegna le celle, invia tasti e ridimensionamenti e gestisce
selezione e appunti. Inoltra anche le copie OSC 52 agli appunti di sistema e
risponde alle interrogazioni del remoto (attributi del dispositivo, posizione
del cursore). Dentro tmux scroll e selezione spettano a tmux: il comando di
attach attiva la modalità mouse di tmux per la sessione e il widget si limita
a inviare gli eventi del mouse.

Regole di paste upload e drag-and-drop vivono in helper Rust, testabili senza
aprire finestre.

## RDP

RDP è un backend a processo esterno:

- Linux: `xfreerdp`
- Windows: `wfreerdp` se disponibile, altrimenti `mstsc`

La configurazione viene validata prima dell'avvio. La password usa il meccanismo
della piattaforma e non finisce nei log. Exit code e coda del log RDP vengono
classificati in messaggi comprensibili.

## Bitwarden

La CLI ufficiale `bw` sostituisce il client crypto Python. Scampi:

- configura il server cloud o un URL self-hosted HTTPS;
- effettua login con password e metodo/codice 2FA opzionali;
- conserva la sessione CLI sbloccata nel keyring;
- elenca, crea, modifica ed elimina note sicure `[Scampi]` / `[Remmona]`;
- sanitizza i campi importati prima di SQLite e delle command line;
- risolve i conflitti con il timestamp `updated_at` più recente;
- esclude i campi locali `last_error`, `last_error_at`, `host_fingerprint`.

La CLI deve essere installata (`bw`). L'app non implementa il protocollo
crittografico Bitwarden.

## Stato rete

`scampi-network` interpreta `tailscale status --json`, preferendo
`Self.TailscaleIPs` e ripiegando sulla lista top-level. Accetta valori `Self` non
oggetto emessi da alcune versioni della CLI. I comandi `tailscale up/down` sono
invocati direttamente: servono permessi operator e Scampi non esegue `sudo` o
`pkexec`.

Le informazioni di rete eseguono `ip -j addr`, `ip -j route show default`
(timeout 2 s ciascuno) e lo stato Tailscale (API locale, poi la CLI, timeout 5 s
ciascuno). Il thread UI non le attende mai: `MainWindow::refreshNetwork()` avvia
una lettura `QtConcurrent` e, mentre è in corso, ne accoda al massimo un'altra.
La chiamano il costruttore, un timer di 10 s, gli eventi di `ip monitor`
(debounce 250 ms), il pulsante aggiorna della dashboard e Tailscale up/down. Il
primo risultato non mostra toast e non riavvia la raggiungibilità (il
caricamento dello snapshot ha già avviato un giro); i successivi la riavviano
quando cambia la LAN/VPN.

## Avvio e thread UI

Regola: nulla che avvii un processo o attenda un socket gira sul thread UI.
Prima di `show()` la finestra legge solo le impostazioni (`config.toml`), crea i
widget, applica il tema e carica lo snapshot da SQLite; la lettura di rete parte
su un worker e il controllo di raggiungibilità gira nel proprio thread
(`scampi-reachability`). Misure e decisioni prese sono in
`plans/features/startup-perf-progress.md`.

Raggiungibilità: al massimo un giro di controlli alla volta (8 in parallelo,
timeout 4 s ciascuno, ogni 20 s). Un tick periodico mentre un giro è ancora in
corso viene saltato. Un nuovo insieme di target (`update`) interrompe il giro in
corso, avvia subito il nuovo e fa ripartire da lì i 20 s. Ogni `update`
incrementa una generazione e `poll` scarta gli eventi delle precedenti, così un
risultato lento non sovrascrive mai uno stato più recente. La barra laterale
applica gli eventi di un poll in un solo passaggio e ignora gli stati ripetuti.

## Livelli di test

| Livello | Comando |
|---|---|
| Test Rust unitari/parity | `cargo test --workspace --all-targets` |
| Server SSH/SFTP/tunnel finto | incluso in `cargo test` |
| Test UI Qt offscreen | `ctest --test-dir build-release` |
| Test live opzionali | test ignorati, vedi [Test di integrazione](test-integrazione.md) |

Il server SSH finto copre autenticazione, host key, SFTP, tunnel, contatori e
cleanup senza rete. I test UI usano `QT_QPA_PLATFORM=offscreen` e non mostrano
finestre.
