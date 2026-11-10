# Test di integrazione

Scampi ha tre livelli di test:

1. test Rust e Qt deterministici, eseguiti a ogni build
2. test SSH/SFTP/tunnel con server finto, anch'essi deterministici
3. test live opzionali contro SSH, Bitwarden, Vaultwarden e RDP reali

I test live sono ignorati per default perché richiedono infrastruttura e
credenziali. Non devono girare in CI senza account dedicati.

## Suite deterministica

```bash
cargo fmt --all -- --check
cargo clippy --workspace --all-targets -- -D warnings
cargo test --workspace --all-targets
cmake --build build-release -j"$(nproc)"
ctest --test-dir build-release --output-on-failure
```

La suite Qt usa `QT_QPA_PLATFORM=offscreen` e non apre finestre.

Il server SSH finto copre autenticazione password, disconnessione, host key
sconosciute e cambiate, filtro percorsi SFTP, forwarding tunnel, contatori byte e
cleanup.


## Script di esecuzione

Usa il runner nativo invece di ricordare i flag di cargo. Entrambi caricano
automaticamente `scripts/live-test.env` quando esiste, a meno che non siano
impostati `SCAMPI_LIVE_ENV` o un env-file esplicito.

Mantieni vuoto il template versionato. Copialo fuori dal repository per le
credenziali reali:

```bash
cp scripts/live-test.env ~/.config/scampi-live.env
chmod 600 ~/.config/scampi-live.env
SCAMPI_LIVE_ENV="$HOME/.config/scampi-live.env" scripts/live-tests.sh --all
```

Linux/macOS:

```bash
scripts/live-tests.sh --ssh
scripts/live-tests.sh --bitwarden
scripts/live-tests.sh --env-file "$HOME/.config/scampi-live.env" --all
scripts/live-tests.sh --rdp-check
scripts/live-tests.sh --ssh --dry-run
```

Windows PowerShell:

```powershell
.\scripts\live-tests.ps1 -Ssh
.\scripts\live-tests.ps1 -Bitwarden
.\scripts\live-tests.ps1 -EnvFile "$env:USERPROFILE\.config\scampi-live.env" -All
.\scripts\live-tests.ps1 -RdpCheck
.\scripts\live-tests.ps1 -Ssh -DryRun
```

Senza flag di suite, entrambi gli script eseguono le suite configurate
nell'ambiente caricato dal template o dal file privato. `--dry-run`/`-DryRun` valida le variabili e stampa il comando
cargo senza eseguirlo. `--rdp-check`/`-RdpCheck` elenca i backend RDP disponibili
e rimanda alla checklist manuale.

Tieni il file env privato (`chmod 600` su Unix) e non versionarlo. Gli script non
stampano mai segreti. Escono con codice 2 se una suite richiesta non ha variabili
o strumenti necessari.

## Test live SSH/SFTP

Prepara host e account di test dedicati. Non usare credenziali di produzione.
Durante il test Scampi scrive le host key solo in un file temporaneo.

```bash
SCAMPI_TEST_SSH_HOST=test-host.example \
SCAMPI_TEST_SSH_USER=scampi-test \
SCAMPI_TEST_SSH_PASSWORD='...' \
cargo test -p scampi-ssh --test live -- --ignored --nocapture
```

Autenticazione con chiave:

```bash
SCAMPI_TEST_SSH_HOST=test-host.example \
SCAMPI_TEST_SSH_USER=scampi-test \
SCAMPI_TEST_SSH_KEY="$HOME/.ssh/scampi-test" \
SCAMPI_TEST_SSH_PASSPHRASE='...' \
cargo test -p scampi-ssh --test live -- --ignored --nocapture
```

Variabili opzionali:

| Variabile | Default | Significato |
|---|---|---|
| `SCAMPI_TEST_SSH_PORT` | `22` | porta SSH |
| `SCAMPI_TEST_SSH_PASSPHRASE` | assente | passphrase chiave |

Il test connette, accetta una host key sconosciuta solo nel `known_hosts`
temporaneo, esegue `printf scampi-live` via exec, elenca la home via SFTP e chiude
la sessione. Non modifica file remoti.

## Test live Bitwarden/Vaultwarden

Il test è read-only: sincronizza ed elenca gli elementi. Non crea o modifica voci.

1. Configura la CLI per cloud o Vaultwarden:

```bash
bw config server https://vault.example.com
bw login
bw unlock
```

2. Esporta il token di sessione sbloccata ed esegui:

```bash
SCAMPI_TEST_BW_SESSION='...' \
cargo test -p scampi-bitwarden --test live -- --ignored --nocapture
```

`SCAMPI_TEST_BW_SESSION` è un segreto. Non metterlo nella history della shell, nei
log CI o in file versionati. Il test fallisce subito se `bw` non è nel `PATH`.

## Smoke test RDP live

RDP è un processo GUI esterno e non è verificabile headless. Esegui questa
checklist manuale su un host usa-e-getta:

- [ ] Linux con `xfreerdp`: la finestra RDP si apre.
- [ ] Sessione Wayland: la finestra esterna è visibile e l'input funziona.
- [ ] Password errata: errore di autenticazione nella coda log della scheda.
- [ ] Certificato non valido e opzione “ignora certificato” si comportano come
      scelto.
- [ ] Toggle fullscreen e chiusura/disconnessione puliscono il processo.
- [ ] Windows con `wfreerdp`: ripeti i controlli.
- [ ] Windows senza `wfreerdp`: fallback a `mstsc`.
- [ ] Resize/riconnessione non lascia processi backend zombie.

Registra versione backend, OS e risultato. Non allegare screenshot con
credenziali o hostname.

## Checklist Vaultwarden live

Usa un vault dedicato:

- [ ] Login cloud con sola password.
- [ ] Login cloud con metodo e codice 2FA.
- [ ] URL self-hosted `https://` accettato; `http://` rifiutato.
- [ ] `bw` mancante produce messaggio di installazione.
- [ ] Una nota sicura `[Scampi]` viene creata con campi sanitizzati.
- [ ] Una nota legacy `[Remmona]` viene importata.
- [ ] Un campo remoto con CR/LF/NUL viene ignorato e non raggiunge SQLite.
- [ ] Conflitto updated-at sceglie il lato più recente e conta un conflitto.
- [ ] Eliminare una connessione elimina la nota remota.
- [ ] Sessione bloccata/scaduta fallisce con messaggio di unlock leggibile.

## Segnalazioni

Includi:

- OS, commit Scampi, versioni Rust/Qt
- prodotto e versione server (OpenSSH, Vaultwarden, FreeRDP)
- comando eseguito (senza segreti)
- risultato atteso e reale
- coda log rilevante con segreti rimossi

Non includere password, token di sessione, codici OTP, chiavi private o impronte
host complete.
